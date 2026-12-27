// SPDX-License-Identifier: GPL-3.0-or-later
#include "Media.hpp"
#ifdef _WIN32
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif
#include <fstream>
#include <chrono>
namespace noir::win {
Worker::Worker():thread([this]{
#ifdef _WIN32
    Apartment apartment;
#endif
    while(true){std::function<void()> next;{std::unique_lock lock(mutex);wake.wait(lock,[&]{return quitting||!tasks.empty();});if(quitting&&tasks.empty())break;next=std::move(tasks.front());tasks.pop_front();}try{next();}catch(...){/* Every UI job reports errors before returning; do not kill a worker on shutdown. */}}}){}
Worker::~Worker(){{std::lock_guard lock(mutex);quitting=true;}wake.notify_all();if(thread.joinable())thread.join();}
void Worker::post(std::function<void()> fn){{std::lock_guard lock(mutex);if(quitting)return;tasks.push_back(std::move(fn));}wake.notify_one();}
void Worker::drain(){auto p=std::make_shared<std::promise<void>>();auto wait=p->get_future();post([p]{p->set_value();});wait.get();}
#ifdef _WIN32
struct Foundation {Foundation(){require(MFStartup(MF_VERSION,MFSTARTUP_LITE),"Media Foundation is unavailable. Windows N needs the Media Feature Pack");}~Foundation(){MFShutdown();}};
static Com<IMFMediaType> floatType(){Com<IMFMediaType> t;require(MFCreateMediaType(t.put()),"Create audio format");require(t->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio),"Set audio type");require(t->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_Float),"Set floating point audio");t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2);t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,48000);t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,32);t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,8);t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,384000);return t;}
std::vector<Stereo> decodeAudio(const std::filesystem::path& path){
    if(!std::filesystem::is_regular_file(path))throw std::runtime_error("Choose a local audio file");Foundation mf;Com<IMFSourceReader> reader;require(MFCreateSourceReaderFromURL(path.c_str(),nullptr,reader.put()),"Open audio file");require(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS,FALSE),"Select audio stream");require(reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM,TRUE),"Select audio stream");auto format=floatType();require(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM,nullptr,format.get()),"Decode stereo 48 kHz audio");
    std::vector<Stereo> result;result.reserve(Rate*10);for(;;){DWORD flags=0;Com<IMFSample> sample;LONGLONG timestamp=0;require(reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM,0,nullptr,&flags,&timestamp,sample.put()),"Decode audio");if(flags&MF_SOURCE_READERF_ERROR)throw std::runtime_error("Audio decoder failed");if(sample){Com<IMFMediaBuffer> buffer;require(sample->ConvertToContiguousBuffer(buffer.put()),"Read decoded audio");BYTE* data=nullptr;DWORD size=0;require(buffer->Lock(&data,nullptr,&size),"Lock decoded audio");if(size%8||result.size()+size/8>size_t(Rate)*300){buffer->Unlock();throw std::runtime_error("A soundboard clip must be at most five minutes");}try{size_t first=result.size();result.resize(first+size/8);memcpy(result.data()+first,data,size);}catch(...){buffer->Unlock();throw;}buffer->Unlock();}if(flags&MF_SOURCE_READERF_ENDOFSTREAM)break;}
    if(result.empty())throw std::runtime_error("Audio file contains no decodable samples");for(auto& s:result){s.l=finite(s.l);s.r=finite(s.r);}return result;
}
void exportAAC(const std::filesystem::path& source,const std::filesystem::path& destination){
    if(source==destination||std::filesystem::exists(destination))throw std::runtime_error("Choose a new AAC destination");Foundation mf;Com<IMFSourceReader> reader;require(MFCreateSourceReaderFromURL(source.c_str(),nullptr,reader.put()),"Open recording for export");auto input=floatType();input->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_PCM);input->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);input->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,4);input->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,192000);require(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM,nullptr,input.get()),"Decode recording for AAC export");
    auto temporary=destination.parent_path()/(L"NOIR_"+guidName()+L".m4a");try{Com<IMFSinkWriter> sink;require(MFCreateSinkWriterFromURL(temporary.c_str(),nullptr,nullptr,sink.put()),"Create AAC export");Com<IMFMediaType> output;require(MFCreateMediaType(output.put()),"Create AAC format");output->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);output->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);output->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2);output->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,48000);output->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);output->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,24000);output->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE,0);DWORD stream=0;require(sink->AddStream(output.get(),&stream),"Add AAC stream");require(sink->SetInputMediaType(stream,input.get(),nullptr),"Connect AAC encoder");require(sink->BeginWriting(),"Begin AAC export");
        for(;;){DWORD flags=0;LONGLONG time=0;Com<IMFSample> sample;require(reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM,0,nullptr,&flags,&time,sample.put()),"Read recording");if(sample){sample->SetSampleTime(time);require(sink->WriteSample(stream,sample.get()),"Encode AAC");}if(flags&MF_SOURCE_READERF_ENDOFSTREAM)break;}require(sink->Finalize(),"Finish AAC export");sink.reset();if(!MoveFileExW(temporary.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH))throw std::runtime_error("Could not save AAC export");
    }catch(...){std::error_code ec;std::filesystem::remove(temporary,ec);throw;}
}
void atomicText(const std::filesystem::path& path,const std::string& text){auto tmp=path.parent_path()/(L"NOIR_"+guidName()+L".tmp");Handle h(CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));if(!h)throw std::runtime_error("Could not create session file");DWORD written=0;if(!WriteFile(h.get(),text.data(),DWORD(text.size()),&written,nullptr)||written!=text.size()||!FlushFileBuffers(h.get())){h.reset();DeleteFileW(tmp.c_str());throw std::runtime_error("Could not write session");}h.reset();if(!MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){DeleteFileW(tmp.c_str());throw std::runtime_error("Could not replace saved session");}}
std::string readText(const std::filesystem::path& path){if(std::filesystem::file_size(path)>1024*1024)throw std::runtime_error("Session file is too large");std::ifstream in(path,std::ios::binary);if(!in)throw std::runtime_error("Could not read session");return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};}
#endif // Windows Media Foundation and Win32 file helpers
Recorder::Recorder(MixerCore&e,Worker&io):core(e),files(io),thread([this]{run();}){}
Recorder::~Recorder(){done=true;if(thread.joinable())thread.join();files.drain();}
void Recorder::post(std::function<void()> fn){std::lock_guard lock(mutex);commands.push_back(std::move(fn));}
void Recorder::setStatus(std::string text){std::lock_guard lock(mutex);message=std::move(text);}
std::string Recorder::status(){std::lock_guard lock(mutex);return message;}
std::filesystem::path Recorder::lastTake(){std::lock_guard lock(mutex);return last;}
void Recorder::start(const std::filesystem::path& path){
    post([this,path]{
        if(writer)return;
        // Audio already queued belongs to replay, not to the new take.
        // Capture the boundary once: later mixer frames stay in the ring.
        const size_t pending=core.recordRing.available();
        Stereo sample;
        for(size_t i=0;i<pending&&core.recordRing.pop(sample);++i)replay.push(sample);
        target=path;takeFailure=nullptr;
        try{writer=std::make_unique<WaveFile>(path);}
        catch(...){takeFailure=std::current_exception();throw;}
        frames=0;recording=true;
        setStatus("Recording stereo 48 kHz / 24-bit WAV…");
    });
}
std::future<TakeStop> Recorder::stop(){
    auto task=std::make_shared<std::packaged_task<TakeStop()>>([this]{
        if(!writer){
            if(takeFailure)std::rethrow_exception(std::exchange(takeFailure,nullptr));
            return TakeStop::Idle;
        }
        try{
            // Snapshot for manual Stop Recording; after the audio host joins,
            // the same snapshot includes its final completed render block.
            size_t pending=core.recordRing.available();
            Stereo sample;
            while(pending--&&core.recordRing.pop(sample)){replay.push(sample);writer->append(&sample,1);++frames;}
            writer->finish();
            writer.reset();
            {std::lock_guard lock(mutex);last=target;}
            recording=false;
            setStatus("Take saved. Ready for AAC export.");
            return TakeStop::Saved;
        }catch(const std::exception& e){
            // This stop returns its own failure (also visible on the Recorder
            // page for a manual stop). Do not replay it on a later idle run.
            writer.reset();recording=false;
            setStatus(e.what());
            throw;
        }
    });
    auto result=task->get_future();
    post([task]{(*task)();});
    return result;
}
std::string stopAudioAndFinalizeTake(Recorder& recorder,const std::function<void()>& joinAudio){
    joinAudio(); // No further samples from this run may arrive after this point.
    try{
        return recorder.stop().get()==TakeStop::Saved ? "Audio stopped. Recording saved." : "Audio stopped.";
    }catch(const std::exception& e){
        return std::string("Audio stopped. Recording could not be saved: ")+e.what();
    }
}
void Recorder::recoverPartials(const std::filesystem::path& directory,std::function<void(WaveRecoveryReport,std::string)> completion){
    // Run recovery on the same command queue as start/stop. This makes the
    // writer check and filesystem repair mutually exclusive with recording.
    post([this,directory,completion=std::move(completion)]() mutable {
        WaveRecoveryReport report;
        std::string error;
        if(writer){
            error="Stop recording before recovering interrupted takes.";
        }else if(!pendingReplay.expired()){
            error="Wait for the replay to finish saving before recovering interrupted takes.";
        }else{
            try{report=recoverWavPartials(directory);}
            catch(const std::exception& exception){error=exception.what();}
        }
        if(completion){
            try{completion(std::move(report),std::move(error));}
            catch(...){setStatus("Could not report recording recovery results.");}
        }
    });
}
void Recorder::resetReplay(){post([this]{replay.clear();Stereo stale;while(core.recordRing.pop(stale)){};});}
void Recorder::saveReplay(const std::filesystem::path& path,int seconds){
    post([this,path,seconds]{
        try{
            auto samples=std::make_shared<std::vector<Stereo>>(replay.snapshot(seconds,&core.recordRing));
            if(samples->empty()){setStatus("Start audio to fill the replay buffer first");return;}
            files.post([this,path,samples]{
                try{
                    WaveFile out(path);
                    out.append(samples->data(),samples->size());out.finish();
                    {std::lock_guard lock(mutex);last=path;}
                    setStatus("Replay saved.");
                }catch(const std::exception& e){setStatus(e.what());}
            });
            pendingReplay=samples;
        }catch(const std::exception& e){
            // A snapshot or enqueue failure belongs to this replay, not the live writer.
            setStatus(e.what());
        }
    });
}
void Recorder::run(){
    auto fail=[this](const std::exception& e){
        if(writer)takeFailure=std::current_exception();
        writer.reset();recording=false;setStatus(e.what());
    };
    auto checkpoint=std::chrono::steady_clock::now();
    std::array<Stereo,4096> block{};
    while(!done){
        try{
            std::deque<std::function<void()>> jobs;
            {std::lock_guard lock(mutex);jobs.swap(commands);}
            // A failed command must not discard a later stop acknowledgment in this batch.
            for(auto& job:jobs){
                try{job();}
                catch(const std::exception& e){fail(e);}
            }
            size_t n=0;
            while(n<block.size()&&core.recordRing.pop(block[n])){replay.push(block[n]);++n;}
            if(writer&&n){writer->append(block.data(),n);frames+=n;}
            if(writer&&std::chrono::steady_clock::now()-checkpoint>std::chrono::seconds(1)){
                writer->checkpoint();checkpoint=std::chrono::steady_clock::now();
            }
            if(!n)std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }catch(const std::exception& e){fail(e);}
    }
    if(writer){try{Stereo v;while(core.recordRing.pop(v))writer->append(&v,1);writer->finish();}catch(const std::exception&e){setStatus(e.what());}writer.reset();}recording=false;
}
}
