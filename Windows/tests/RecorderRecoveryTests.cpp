// SPDX-License-Identifier: GPL-3.0-or-later
#include "Media.hpp"
#include <chrono>
#include <fstream>
#include <iostream>

using namespace noir;
using namespace noir::win;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

static void check(bool result,const char* message){
    if(!result)throw std::runtime_error(message);
    std::cout<<"PASS "<<message<<'\n';
}
static std::shared_future<WaveRecoveryReport> completed(Recorder& recorder,const fs::path& dir){
    auto result=recorder.recoverPartials(dir);
    check(result.wait_for(5s)==std::future_status::ready,"Recovery command responds without blocking another worker");
    return result;
}
static bool rejected(Recorder& recorder,const fs::path& dir,const char* expected){
    auto result=completed(recorder,dir);
    try{(void)result.get();}
    catch(const std::runtime_error& e){return std::string(e.what())==expected;}
    return false;
}
static bool matchesPCM(const fs::path& path,const std::vector<Stereo>& expected){
    if(!fs::exists(path)||fs::file_size(path)!=44+6*expected.size())return false;
    std::ifstream input(path,std::ios::binary);
    std::array<uint8_t,44> header{};
    if(!input.read(reinterpret_cast<char*>(header.data()),44)||
       read32(header.data()+40)!=expected.size()*6)return false;
    SampleFormat format;format.bits=format.validBits=24;format.floating=false;
    for(auto s:expected){
        std::array<uint8_t,6> data{};
        if(!input.read(reinterpret_cast<char*>(data.data()),6))return false;
        if(format.read(data.data(),0)!=s.l||format.read(data.data(),1)!=s.r)return false;
    }
    return true;
}
int main(){try{
    const auto dir=fs::temp_directory_path()/("NOIR-queue-test-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if(!fs::create_directory(dir))throw std::runtime_error("Could not allocate temporary fixture directory");
    struct Cleanup{fs::path dir;~Cleanup(){std::error_code ec;fs::remove_all(dir,ec);}} cleanup{dir};
    const auto live=dir/"NOIR_live.wav",livePartial=dir/"NOIR_live.partial.wav";
    const auto stale=dir/"NOIR_stale.wav",stalePartial=dir/"NOIR_stale.partial.wav";
    const auto replay=dir/"NOIR_replay_test.wav",bad=dir/"NOIR_bad.partial.wav";
    std::vector<Stereo> audio;
    for(int i=0;i<128;++i)audio.push_back({float(i)/256,-float(i+1)/256});
    {WaveFile unfinished(stale);unfinished.append(audio.data(),audio.size());}
    {std::ofstream malformed(bad,std::ios::binary);malformed<<"not a NOIR recording";}
    Worker files;auto core=std::make_unique<MixerCore>();Recorder recorder(*core,files);
    recorder.start(live);
    check(rejected(recorder,dir,"Stop recording before recovering interrupted takes."),"Start followed immediately by recovery protects the live take");
    check(fs::exists(livePartial)&&fs::exists(stalePartial),"Blocked recovery leaves both partial files untouched");
    for(auto s:audio)if(!core->recordRing.push(s))throw std::runtime_error("Synthetic input ring full");
    recorder.stop();
    // Hold just the replay I/O queue; recovery must reject outstanding saves
    // even before that job opens the file. Never capture references across a timeout.
    auto gate=std::make_shared<std::promise<void>>();
    files.post([wait=gate->get_future().share()]{(void)wait.wait_for(10s);});
    recorder.saveReplay(replay,5);
    check(rejected(recorder,dir,"Wait for the replay to finish saving before recovering interrupted takes."),"Pending replay writes are protected without blocking recording commands");
    check(fs::exists(stalePartial)&&!fs::exists(replay),"Recovery does not touch files while the replay is queued");
    gate->set_value();files.drain();
    auto result=completed(recorder,dir).get();
    check(matchesPCM(live,audio)&&matchesPCM(replay,audio),"Finalized live and replay takes preserve both PCM24 channels");
    check(result.recovered.size()==1&&!fs::exists(stalePartial)&&matchesPCM(result.recovered.front(),audio),"After stopping, only the abandoned valid take is repaired");
    check(result.failures.size()==1&&result.failures.front().partial==bad&&fs::exists(bad),"Malformed partial is reported and retained");
    const auto second=dir/"NOIR_second.wav";
    recorder.start(second);
    check(rejected(recorder,dir,"Stop recording before recovering interrupted takes."),"Recorder accepts another take after a successful scan");
    for(auto s:audio)if(!core->recordRing.push(s))throw std::runtime_error("Synthetic input ring full");
    recorder.stop();
    auto afterStop=completed(recorder,dir).get();
    check(afterStop.recovered.empty()&&matchesPCM(second,audio),"Stop immediately followed by recovery finalizes the take before scanning");
    return 0;
}catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}}
