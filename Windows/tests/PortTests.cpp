// SPDX-License-Identifier: GPL-3.0-or-later
#include "Session.hpp"
#include "WaveFile.hpp"
#include <iostream>
#include <fstream>
#include <chrono>
using namespace noir;using namespace noir::win;
int main(){int count=0;auto check=[&](bool ok,const char* name){if(!ok)throw std::runtime_error(name);std::cout<<"PASS "<<++count<<" "<<name<<'\n';};auto rejects=[&](auto fn,const char* name){bool fail=false;try{fn();}catch(...){fail=true;}check(fail,name);};auto folder=std::filesystem::temp_directory_path()/("NoirPortTests-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));std::filesystem::create_directory(folder);try{
Session s;s.name="Studio \"two\" — test";s.channels[2].device="endpoint-{test}";s.channels[1].sends[3]=.5;s.clips[3]={"managed.wav","A name with spaces",.8f,.02f,true};auto restored=Session::parse(s.serialize());check(restored.serialize()==s.serialize(),"Session round trip preserves Unicode, routing and clips");
rejects([&]{Session::parse(s.serialize()+"junk");},"Session rejects trailing data");rejects([&]{Session::parse("NOIR_WINDOWS 2\n");},"Session rejects unknown version");rejects([&]{Session::parse(s.serialize().substr(0,150));},"Session rejects truncation");
auto bad=s;bad.channels[0].effect.p[Pitch]=NAN;rejects([&]{bad.validate();},"Session rejects NaN");bad=s;bad.channels[0].effect.order[1]=0;rejects([&]{bad.validate();},"Session rejects duplicate stages");bad=s;bad.clips[0].file="../private.wav";rejects([&]{bad.validate();},"Session rejects clip traversal");bad=s;bad.shortcuts[1]=bad.shortcuts[0];rejects([&]{bad.validate();},"Session rejects duplicate shortcuts");bad=s;bad.channels[0].pair=32;rejects([&]{bad.validate();},"Session rejects unavailable pair range");
auto core=std::make_unique<MixerCore>();s.apply(*core);check(core->channels[1].sends[3]==.5f,"Session applies independent bus sends");for(int p=0;p<7;++p){s.preset(p);s.validate();}check(true,"All seven presets validate");
for(int bits:{16,24,32}){SampleFormat f;f.floating=false;f.bits=f.validBits=bits;f.validate();std::array<uint8_t,16> bytes{};for(float v:{-1.f,-.5f,0.f,.25f,.999f}){f.write(bytes.data(),0,v);f.write(bytes.data(),1,-v);auto v2=f.stereo(bytes.data(),0);if(std::abs(v2.l-v)>1e-4||std::abs(v2.r-std::clamp(-v,-1.f,1.f))>1e-4)throw std::runtime_error("PCM round trip");}check(true,bits==16?"PCM16 conversion":bits==24?"PCM24 sign extension":"PCM32 conversion");}
SampleFormat f;f.floating=false;f.bits=32;f.validBits=24;std::array<uint8_t,16> b{};f.write(b.data(),0,.75f);check(b[0]==0&&std::abs(f.read(b.data(),0)-.75f)<1e-6,"24 valid bits in 32-bit container");f.channels=1;f.write(b.data(),0,-.25);auto mono=f.stereo(b.data(),0);check(mono.l==mono.r&&mono.l==-.25,"Mono input duplicates to stereo");rejects([&]{f.stereo(b.data(),1);},"Invalid channel pair rejected");f=SampleFormat{};float nan=NAN;memcpy(b.data(),&nan,4);check(f.read(b.data(),0)==0,"Capture sanitizes non-finite float");f.write(b.data(),0,2);check(f.read(b.data(),0)==1,"Output float clips to device range");f.channels=0;rejects([&]{f.validate();},"Invalid device format rejected");
// Check the same frame writer used by the WASAPI output loop.
for(int bits:{16,24,32,0}){
    SampleFormat format;
    format.floating=bits==0;
    format.bits=format.validBits=bits?bits:32;
    format.channels=1;
    std::array<uint8_t,32> frame{};
    auto renderMono=[&](Stereo sample){
        format.writeStereoPair(frame.data(),0,sample);
        return format.read(frame.data(),0);
    };
    bool folds=renderMono({0,.75f})==.375f&&renderMono({.75f,0})==.375f&&
               renderMono({-.5f,-.5f})==-.5f&&renderMono({.5f,-.5f})==0;
    format.channels=4;
    frame.fill(0x5a);
    const auto guard=frame;
    const size_t pairOffset=2*(format.bits/8);
    format.writeStereoPair(frame.data(),1,{.25f,-.75f});
    bool stereo=format.read(frame.data(),2)==.25f&&format.read(frame.data(),3)==-.75f&&
                std::equal(frame.begin(),frame.begin()+pairOffset,guard.begin())&&
                std::equal(frame.begin()+format.stride(),frame.end(),guard.begin()+format.stride());
    format.channels=3;
    frame=guard;
    format.writeStereoPair(frame.data(),1,{0,-.5f});
    bool odd=format.read(frame.data(),2)==-.25f&&
             std::equal(frame.begin(),frame.begin()+pairOffset,guard.begin())&&
             std::equal(frame.begin()+format.stride(),frame.end(),guard.begin()+format.stride());
    check(folds&&stereo&&odd,bits==16?"PCM16 mono fold and stereo placement":bits==24?"PCM24 mono fold and stereo placement":bits==32?"PCM32 mono fold and stereo placement":"Float32 mono fold and stereo placement");
}
std::array<Stereo,1024> samples{};for(size_t i=0;i<samples.size();++i)samples[i]={float(std::sin(i*.1)*.25),float(std::cos(i*.1)*.25)};auto wav=folder/"take.wav";{WaveFile out(wav);out.append(samples.data(),samples.size());out.finish();}std::ifstream input(wav,std::ios::binary);std::array<uint8_t,44> header{};input.read(reinterpret_cast<char*>(header.data()),44);input.close();check(read32(header.data()+40)==6144&&std::filesystem::file_size(wav)==6188,"PCM24 WAV final header matches frames");rejects([&]{WaveFile duplicate(wav);},"Recorder refuses to overwrite a take");
auto interrupted=folder/"interrupted.wav";{WaveFile partial(interrupted);partial.append(samples.data(),512);partial.checkpoint();}auto partial=folder/"interrupted.partial.wav";{std::ofstream trailing(partial,std::ios::binary|std::ios::app);trailing<<"x";}auto recovered=WaveFile::recover(partial);check(std::filesystem::file_size(recovered)==44+512*6&&!std::filesystem::exists(partial),"Recovery trims incomplete trailing PCM frame");
auto wrong=folder/"wrong.partial.wav";{std::ofstream out(wrong);out<<std::string(80,'x');}rejects([&]{WaveFile::recover(wrong);},"Recovery rejects other file formats");
Replay replay(10);for(int i=0;i<25;++i)replay.push({float(i),float(-i)});auto saved=replay.snapshot(5);check(saved.size()==10&&saved.front().l==15&&saved.back().l==24,"Replay retains chronological tail after wrap");replay.clear();check(replay.snapshot(30).empty(),"Changing record source can clear replay");
// Pending mixer frames complete the requested tail without displacing newer
// audio, exceeding the configured window, or consuming the active take's data.
{
    Replay history(5);auto pending=std::make_unique<AudioRing>();
    for(int i=0;i<7;++i)history.push({float(i),float(-i)});
    auto hasTail=[&](int start,int count){
        auto snapshot=history.snapshot(5,pending.get());
        if(snapshot.size()!=size_t(count))return false;
        for(int i=0;i<count;++i)
            if(snapshot[i].l!=start+i||snapshot[i].r!=-(start+i))return false;
        return true;
    };
    pending->push({7,-7});pending->push({8,-8});
    check(hasTail(4,5)&&pending->available()==2,"Replay window combines wrapped history with pending stereo");
    for(int i=9;i<14;++i)pending->push({float(i),float(-i)});
    check(hasTail(9,5)&&pending->available()==7,"A pending tail longer than the replay window keeps only its newest frames");
    history.clear();
    check(hasTail(9,5),"A first replay can be saved before its first pending frames drain");
    Replay longHistory(Rate*6);pending->reset(); // no producer is running in this fixture
    const int end=Rate*5+11;
    for(int i=0;i<end-8;++i)longHistory.push({float(i),float(-i)});
    for(int i=end-8;i<end;++i)pending->push({float(i),float(-i)});
    const auto five=longHistory.snapshot(5,pending.get());
    check(five.size()==size_t(Rate*5)&&five.front().l==11&&five.back().r==-(end-1)&&pending->available()==8,
          "Five-second replay stays at exactly 240000 frames when a pending tail is appended");
}
std::filesystem::remove_all(folder);std::cout<<count<<" tests passed\n";return 0;
}catch(const std::exception&e){std::cerr<<"FAIL "<<e.what()<<'\n';std::filesystem::remove_all(folder);return 1;}}
