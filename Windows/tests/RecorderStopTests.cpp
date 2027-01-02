// SPDX-License-Identifier: GPL-3.0-or-later
#include "Media.hpp"
#include <chrono>
#include <fstream>
#include <iostream>

using namespace noir;
using namespace noir::win;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

static void check(bool ok,const char* label){
    if(!ok)throw std::runtime_error(label);
    std::cout<<"PASS "<<label<<'\n';
}
static std::vector<unsigned char> bytes(const fs::path& file){
    std::ifstream in(file,std::ios::binary);
    return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};
}
// Independently encode the known integer test pattern (two different channels).
static Stereo frame(int i){return {float(i+1)/1024.f,-float(i+3)/1024.f};}
static bool matches(const fs::path& file,int count,int first=0){
    const auto data=bytes(file);
    if(data.size()!=size_t(44+6*count)||read32(data.data()+4)!=36+6u*count||
       read32(data.data()+40)!=6u*count)return false;
    for(int i=0;i<count;++i){
        const uint32_t lr[]={uint32_t((first+i+1)*8192),uint32_t(-(first+i+3)*8192)};
        for(int c=0;c<2;++c)for(int b=0;b<3;++b)
            if(data[44+i*6+c*3+b]!=uint8_t(lr[c]>>(8*b)))return false;
    }
    return true;
}
static void push(MixerCore& core,int begin,int end){
    for(int i=begin;i<end;++i)if(!core.recordRing.push(frame(i)))throw std::runtime_error("Fixture ring overflow");
}
static void waitForStart(Recorder& recorder,const fs::path& path){
    recorder.start(path);
    auto deadline=std::chrono::steady_clock::now()+5s;
    while(!recorder.recording&&std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(1ms);
    check(recorder.recording,"Fixture take opens on recorder thread");
}
// Hold the recorder *inside* a queued callback, so its stop can't complete by
// accident before the test has inspected the acknowledgment. Time-limited even
// if an assertion throws; the callback captures only owned synchronization.
static auto holdRecorder(Recorder& recorder,const fs::path& dir){
    auto entered=std::make_shared<std::promise<void>>(),release=std::make_shared<std::promise<void>>();
    auto enteredResult=entered->get_future();
    recorder.recoverPartials(dir,[entered,wait=release->get_future().share()](WaveRecoveryReport,std::string){
        entered->set_value();(void)wait.wait_for(5s);
    });
    check(enteredResult.wait_for(5s)==std::future_status::ready,"Test owns recorder queue barrier");
    return release;
}

// Use the same asynchronous completion that the Recovery page consumes.
// Its order relative to start/saveReplay is defined by the recorder command queue.
using RecoveryResult=std::pair<WaveRecoveryReport,std::string>;
static RecoveryResult recover(Recorder& recorder,const fs::path& dir){
    auto p=std::make_shared<std::promise<RecoveryResult>>();
    auto future=p->get_future();
    recorder.recoverPartials(dir,[p](WaveRecoveryReport report,std::string error){
        p->set_value({std::move(report),std::move(error)});
    });
    if(future.wait_for(5s)!=std::future_status::ready)
        throw std::runtime_error("Recovery did not respond while the file worker was busy");
    return future.get();
}

int main(){try{
    auto dir=fs::temp_directory_path()/("NOIR-stop-test-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if(!fs::create_directory(dir))throw std::runtime_error("Fixture directory exists");
    struct Cleanup{fs::path dir;~Cleanup(){std::error_code ec;fs::remove_all(dir,ec);}} cleanup{dir};
    Worker files;auto core=std::make_unique<MixerCore>();Recorder recorder(*core,files);
    check(stopAudioAndFinalizeTake(recorder,[]{})=="Audio stopped."&&recorder.lastTake().empty(),
          "Stopping idle audio does not announce or create a recording");

    const auto pending=dir/"pending.wav";
    recorder.start(pending);
    check(stopAudioAndFinalizeTake(recorder,[]{})=="Audio stopped. Recording saved."&&matches(pending,0),
          "Start immediately followed by stop processes pending start first");

    const auto live=dir/"live.wav";
    waitForStart(recorder,live);
    const auto emptyReplay=dir/"NOIR_empty.wav";
    recorder.saveReplay(emptyReplay,5);
    auto early=recover(recorder,dir); // barrier after the replay command
    files.drain();
    check(early.second=="Stop recording before recovering interrupted takes."&&recorder.recording&&
          recorder.status()=="Start audio to fill the replay buffer first"&&
          fs::exists(dir/"live.partial.wav")&&!fs::exists(emptyReplay)&&!fs::exists(dir/"NOIR_empty.partial.wav"),
          "Empty replay reports why it was skipped without closing or replacing the active take");
    push(*core,0,17);
    std::promise<std::shared_ptr<std::promise<void>>> joinEntered;
    std::promise<void> releaseProducer,joinFinished;
    auto enter=joinEntered.get_future();
    auto finish=joinFinished.get_future();
    auto producer=std::async(std::launch::async,[&,wait=releaseProducer.get_future()]{
        if(wait.wait_for(5s)!=std::future_status::ready)throw std::runtime_error("Producer gate timeout");
        push(*core,17,227); // A last callback already running at requestStop().
    });
    auto stop=std::async(std::launch::async,[&]{
        return stopAudioAndFinalizeTake(recorder,[&]{joinEntered.set_value(holdRecorder(recorder,dir));producer.get();joinFinished.set_value();});
    });
    check(enter.wait_for(5s)==std::future_status::ready&&recorder.recording&&!fs::exists(live)&&stop.wait_for(0ms)!=std::future_status::ready,
          "Stop waits for the producer's last callback");
    auto recorderGate=enter.get();
    releaseProducer.set_value();
    check(finish.wait_for(5s)==std::future_status::ready&&stop.wait_for(10ms)!=std::future_status::ready&&!fs::exists(live),
          "Joining the producer alone does not publish a saved status");
    recorderGate->set_value();
    check(stop.wait_for(5s)==std::future_status::ready&&stop.get()=="Audio stopped. Recording saved."&&
          !recorder.recording&&recorder.lastTake()==live,"Success is visible only after publishing the WAV");
    check(matches(live,227),"Both channels of the entire in-flight tail match exact PCM24");

    // Recovery must not race another worker's queued replay writer. Hold the
    // queue, not the recording thread; include a failed replay after a good one.
    const auto replay=dir/"NOIR_replay.wav",occupied=dir/"NOIR_occupied.wav";
    const auto abandoned=dir/"NOIR_abandoned.wav",partial=dir/"NOIR_abandoned.partial.wav";
    {WaveFile w(abandoned);const auto sample=frame(0);w.append(&sample,1);}
    {std::ofstream(occupied,std::ios::binary)<<"busy";}
    auto releaseFiles=std::make_shared<std::promise<void>>();
    files.post([wait=releaseFiles->get_future().share()]{(void)wait.wait_for(10s);});
    recorder.saveReplay(replay,5);
    recorder.saveReplay(occupied,5);
    recorder.resetReplay();
    recorder.saveReplay(emptyReplay,5); // Must not clear the older outstanding write.
    auto denied=recover(recorder,dir);
    // Release before assertions so a failing test need not wait for the timeout.
    const bool untouched=fs::exists(partial)&&!fs::exists(replay);
    releaseFiles->set_value();files.drain();
    check(denied.second=="Wait for the replay to finish saving before recovering interrupted takes."&&
          denied.first.recovered.empty()&&untouched,"Recovery refuses promptly without touching files while replays are queued");
    check(matches(replay,227)&&bytes(occupied)==std::vector<unsigned char>({'b','u','s','y'})&&
          recorder.lastTake()==replay,"Queued replays preserve exact PCM, a colliding destination and the last successful export target");
    auto repaired=recover(recorder,dir);
    check(repaired.second.empty()&&repaired.first.failures.empty()&&repaired.first.recovered.size()==1&&
          matches(repaired.first.recovered.front(),1)&&!fs::exists(partial),
          "Recovery resumes after both successful and failed replay jobs leave the file queue");

    const auto collision=dir/"collision.wav";
    waitForStart(recorder,collision);push(*core,0,73);
    {std::ofstream(collision,std::ios::binary)<<"occupied";}
    auto error=stopAudioAndFinalizeTake(recorder,[]{});
    check(error.find("Recording could not be saved: Destination appeared")!=std::string::npos,
          "Publication collision reports failure instead of saved");
    check(bytes(collision)==std::vector<unsigned char>({'o','c','c','u','p','i','e','d'})&&
          matches(dir/"collision.partial.wav",73)&&recorder.lastTake()==replay&&!recorder.recording,
          "Collision leaves destination untouched, exact PCM in the partial, and previous export target intact");

    check(stopAudioAndFinalizeTake(recorder,[]{})=="Audio stopped.","An idle stop does not repeat a previously acknowledged collision");
    const auto manual=dir/"manual.wav";
    waitForStart(recorder,manual);
    {std::ofstream(manual)<<"busy";}
    (void)recorder.stop(); // Recorder button is asynchronous; detail remains on its page.
    check(stopAudioAndFinalizeTake(recorder,[]{})=="Audio stopped."&&
          recorder.status().find("Destination appeared")!=std::string::npos,
          "Manual stop failure remains visible on Recorder without claiming a save on a later audio stop");

    // Put a failing start and stop in the exact same batch. The following stop
    // must report the start error and must not disappear with the failed job.
    auto gate=holdRecorder(recorder,dir);
    recorder.start(collision);
    auto afterFailedStart=recorder.stop();
    gate->set_value();
    check(afterFailedStart.wait_for(5s)==std::future_status::ready,"Stop resolves despite an earlier command failure");
    std::string startError;
    try{(void)afterFailedStart.get();}catch(const std::exception& e){startError=e.what();}
    check(startError=="Recording destination already exists","Stop reports failed start, not idle or broken promise");
    check(stopAudioAndFinalizeTake(recorder,[]{})=="Audio stopped.","Reported start failure clears for a subsequent idle stop");
    const auto next=dir/"after.wav";
    waitForStart(recorder,next);push(*core,0,9);
    check(stopAudioAndFinalizeTake(recorder,[]{})=="Audio stopped. Recording saved."&&matches(next,9),
          "Recorder can save another take after failure");
    // The first packet drains to history after the gate. Put a second packet
    // in the mixer ring immediately before Save Replay in the next job batch,
    // so the ordinary background drain cannot hide a stale snapshot.
    const auto ongoing=dir/"ongoing.wav",instant=dir/"instant.wav",again=dir/"again.wav";
    recorder.resetReplay();
    waitForStart(recorder,ongoing);
    auto tailGate=holdRecorder(recorder,dir);
    push(*core,0,13);
    recorder.recoverPartials(dir,[&](WaveRecoveryReport,std::string){push(*core,13,31);});
    recorder.saveReplay(instant,5);
    recorder.saveReplay(again,5);
    auto end=recorder.stop();
    tailGate->set_value();
    check(end.wait_for(5s)==std::future_status::ready&&end.get()==TakeStop::Saved&&matches(ongoing,31),
          "Two rapid Save Replay requests do not consume or duplicate frames in the active take");
    files.drain();
    check(matches(instant,31)&&matches(again,31),
          "Both replay WAVs include the chronological drained history and the exact pending stereo tail");
    // Queue the producer packets and both starts together so the periodic
    // drain cannot accidentally preserve the pre-start packet for us.
    const auto fresh=dir/"fresh.wav",acrossStart=dir/"across-start.wav";
    recorder.resetReplay();
    auto startGate=holdRecorder(recorder,dir);
    recorder.recoverPartials(dir,[&](WaveRecoveryReport,std::string){push(*core,0,7);});
    recorder.start(ongoing); // Filename already exists: this must not erase replay, either.
    auto refused=recorder.stop();
    recorder.recoverPartials(dir,[&](WaveRecoveryReport,std::string){push(*core,7,13);});
    recorder.start(fresh);
    recorder.recoverPartials(dir,[&](WaveRecoveryReport,std::string){push(*core,13,31);});
    auto finished=recorder.stop();
    recorder.saveReplay(acrossStart,5);
    auto queuedReplay=recorder.stop(); // idle command after saveReplay has queued its file job
    startGate->set_value();
    std::string refusal;
    try{(void)refused.get();}catch(const std::exception& e){refusal=e.what();}
    check(refusal=="Recording destination already exists"&&matches(ongoing,31),
          "A refused start leaves the existing take intact");
    check(finished.get()==TakeStop::Saved&&matches(fresh,18,13),
          "A new take contains exactly the post-start frames and no pre-roll");
    check(queuedReplay.get()==TakeStop::Idle,"Replay does not start another take");
    files.drain();
    check(matches(acrossStart,31),"Replay preserves all PCM across Start Recording without a gap");
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}}
