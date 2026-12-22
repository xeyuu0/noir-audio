// SPDX-License-Identifier: GPL-3.0-or-later
#include "Wasapi.hpp"
#include "Media.hpp"
#include "Broadcast.hpp"
#include "Session.hpp"
#include <iostream>
#include <chrono>
#include <array>
#include <fstream>
using namespace noir;using namespace noir::win;
// Save Replay is valid as soon as the audio engine starts, before its first callback.
static void checkEarlyReplay(const std::filesystem::path& dir, auto&& check) {
    Worker files;
    auto core = std::make_unique<MixerCore>();
    Recorder recorder(*core, files);
    const auto take = dir / "early-take.wav", replay = dir / "early-replay.wav";
    const auto waitFor = [](auto predicate) {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!predicate() && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return predicate();
    };

    recorder.start(take);
    check(waitFor([&]{ return recorder.recording.load(); }), "Empty replay fixture starts a take");
    recorder.saveReplay(replay, 5);
    check(waitFor([&]{ return recorder.status() == "Start audio to fill the replay buffer first"; }),
          "Empty replay gives actionable feedback");
    check(recorder.recording.load(), "Empty replay leaves the live recorder active");
    files.drain();
    check(std::filesystem::exists(dir / "early-take.partial.wav") &&
          !std::filesystem::exists(replay) && !std::filesystem::exists(dir / "early-replay.partial.wav"),
          "Rejected replay creates no WAV and leaves the live partial intact");

    const std::array<Stereo, 3> pcm{{{0.25f,-0.5f},{-0.75f,0.125f},{0.5f,-0.25f}}};
    for (auto frame : pcm)
        if (!core->recordRing.push(frame)) throw std::runtime_error("Test ring unexpectedly full");
    recorder.stop();
    check(waitFor([&]{ return recorder.lastTake() == take; }), "Live take still finalizes after empty replay");
    // Signed little-endian PCM24: verify both channels of each frame, without a codec or device.
    const std::array<uint8_t, 18> expected{{0,0,0x20, 0,0,0xc0, 0,0,0xa0, 0,0,0x10, 0,0,0x40, 0,0,0xe0}};
    std::ifstream wav(take, std::ios::binary);
    std::array<uint8_t, 44> header{};
    std::array<uint8_t, 18> bytes{};
    wav.read(reinterpret_cast<char*>(header.data()), header.size());
    wav.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    check(wav.good() && read32(header.data()+40) == expected.size() &&
          bytes == expected && wav.peek() == std::char_traits<char>::eof(),
          "Final take preserves the exact queued PCM24 stereo frames");
}
int main(int argc,char** argv){int passed=0;auto check=[&](bool value,const char* text){if(!value)throw std::runtime_error(text);std::cout<<"PASS "<<++passed<<" "<<text<<'\n';};try{Apartment apartment;
if(argc>1&&std::string(argv[1])=="--devices"){for(auto& d:endpoints())std::cout<<(d.input?"INPUT ":"OUTPUT ")<<utf8(d.name)<<"\n";return 0;}
auto dir=std::filesystem::temp_directory_path()/(L"NOIR-tests-"+guidName());std::filesystem::create_directory(dir);struct Cleanup{std::filesystem::path p;~Cleanup(){std::error_code e;std::filesystem::remove_all(p,e);}}clean{dir};
check(wide(utf8(L"NOIR 音声 — voix"))==L"NOIR 音声 — voix","UTF-8 and UTF-16 round trip");check(quoteArgument(L"C:\\Audio Folder\\")==L"\"C:\\Audio Folder\\\\\"","Windows argument quoting preserves trailing slash");check(quoteArgument(L"a\"b")==L"\"a\\\"b\"","Windows argument quoting escapes quotes");
BroadcastConfig config;config.url=L"rtmps://example.invalid/live/key";auto args=broadcastArguments(config);check(std::find(args.begin(),args.end(),L"-tls_verify")!=args.end(),"Secure streaming verifies certificates");bool reject=false;config.url=L"file:///C:/unrelated";try{broadcastArguments(config);}catch(...){reject=true;}check(reject,"Streaming rejects file destinations");
Session session;auto saved=dir/L"Unicode 音声.noirwin";atomicText(saved,session.serialize());session.name="Changed";atomicText(saved,session.serialize());check(Session::parse(readText(saved)).name=="Changed","Atomic Unicode session replacement");
std::vector<Stereo> tone(Rate);for(int i=0;i<Rate;++i)tone[i]={float(.1*std::sin(2*M_PI*440*i/Rate)),float(.1*std::sin(2*M_PI*660*i/Rate))};auto wav=dir/L"test.wav";{WaveFile f(wav);f.append(tone.data(),tone.size());f.finish();}auto decoded=decodeAudio(wav);check(decoded.size()==tone.size(),"Media Foundation decodes PCM24 stereo");double error=0;for(size_t i=0;i<tone.size();++i)error=std::max(error,double(std::abs(decoded[i].l-tone[i].l)));check(error<1e-5,"Decoded PCM24 preserves samples");auto aac=dir/L"test.m4a";exportAAC(wav,aac);check(std::filesystem::file_size(aac)>1024,"Media Foundation exports AAC");auto aacFrames=decodeAudio(aac);check(aacFrames.size()>Rate*.9&&aacFrames.size()<Rate*1.1,"Exported AAC decodes with expected duration");
{Worker files;auto core=std::make_unique<MixerCore>();{Recorder recorder(*core,files);auto activeTake=dir/L"NOIR_recorded.wav";recorder.start(activeTake);for(int i=0;i<200&&!recorder.recording;++i)Sleep(5);check(recorder.recording,"Recorder starts on worker");auto activePartial=activeTake;activePartial.replace_extension(".partial.wav");std::promise<std::string> recoveryResult;auto recoveryDone=recoveryResult.get_future();recorder.recoverPartials(dir,[&recoveryResult](WaveRecoveryReport,std::string error){recoveryResult.set_value(std::move(error));});check(recoveryDone.wait_for(std::chrono::seconds(2))==std::future_status::ready,"Recovery request completes while recording");check(recoveryDone.get()=="Stop recording before recovering interrupted takes.","Active recording blocks recovery");check(std::filesystem::exists(activePartial),"Active partial remains in place during recovery request");for(auto s:tone){while(!core->recordRing.push(s))Sleep(1);}recorder.stop();for(int i=0;i<200&&recorder.recording;++i)Sleep(5);check(!recorder.recording&&std::filesystem::exists(activeTake),"Recorder stops and finalizes");check(decodeAudio(activeTake).size()==tone.size(),"Recorder stop preserves every queued sample");}files.drain();}
checkEarlyReplay(dir, check);
// Batch recovery must continue past a damaged partial and preserve that file.
auto recoveryFinal=dir/L"NOIR_recovery.wav";auto recoveryPartial=recoveryFinal;recoveryPartial.replace_extension(".partial.wav");
{WaveFile interrupted(recoveryFinal);interrupted.append(tone.data(),tone.size());}
FILE* stale=updateFile(recoveryPartial);if(!stale)throw std::runtime_error("Could not open interrupted WAV fixture");
std::array<uint8_t,4> zero{};
if(fseek(stale,4,SEEK_SET)||fwrite(zero.data(),1,4,stale)!=4||fseek(stale,40,SEEK_SET)||fwrite(zero.data(),1,4,stale)!=4){fclose(stale);throw std::runtime_error("Could not stale interrupted WAV header");}
const std::array<uint8_t,3> torn{{0x12,0x34,0x56}};
if(fseek(stale,0,SEEK_END)||fwrite(torn.data(),1,torn.size(),stale)!=torn.size()){fclose(stale);throw std::runtime_error("Could not append torn WAV tail");}
syncFile(stale);fclose(stale);
auto brokenFinal=dir/L"NOIR_broken.wav";auto brokenPartial=brokenFinal;brokenPartial.replace_extension(".partial.wav");
{WaveFile interrupted(brokenFinal);interrupted.append(tone.data(),tone.size());}
FILE* broken=updateFile(brokenPartial);if(!broken)throw std::runtime_error("Could not open malformed WAV fixture");
const std::array<uint8_t,4> invalidTag{{'B','A','D','!'}};
if(fseek(broken,8,SEEK_SET)||fwrite(invalidTag.data(),1,invalidTag.size(),broken)!=invalidTag.size()){fclose(broken);throw std::runtime_error("Could not corrupt WAV fixture tag");}
syncFile(broken);fclose(broken);
auto recoveryReport=recoverWavPartials(dir);
check(recoveryReport.recovered.size()==1&&recoveryReport.failures.size()==1,"batch recovery continues after malformed partial");
check(recoveryReport.failures.front().partial==brokenPartial&&std::filesystem::exists(brokenPartial),"malformed partial remains available for inspection");
auto recoveredPath=recoveryReport.recovered.front();
check(!std::filesystem::exists(recoveryPartial)&&std::filesystem::exists(recoveredPath),"valid interrupted partial is moved to a recovered take");
check(std::filesystem::file_size(recoveredPath)==44+tone.size()*6,"recovery truncates torn trailing bytes and repairs WAV lengths");
check(decodeAudio(recoveredPath).size()==tone.size(),"recovered WAV decodes all complete stereo frames");
std::cout<<passed<<" Windows native service tests passed\n";return 0;}catch(const std::exception&e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}}
