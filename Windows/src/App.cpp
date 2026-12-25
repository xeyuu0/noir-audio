// SPDX-License-Identifier: GPL-3.0-or-later
#include "Wasapi.hpp"
#include "Media.hpp"
#include "Session.hpp"
#include "Broadcast.hpp"
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <shellapi.h>
#include <unordered_map>
#include <fstream>
#include <iomanip>
#include <sstream>
#include "Glass.hpp"
using namespace noir;
using namespace noir::win;
namespace {
constexpr UINT completeMessage=WM_APP+1;
constexpr COLORREF background=RGB(15,15,15),surface=RGB(43,43,43),border=RGB(86,86,86),textColor=RGB(246,246,246),secondary=RGB(186,186,186);
const wchar_t* sections[]={L"Dashboard",L"Audio Mixer",L"Virtual Devices",L"Voice Effects",L"Soundboard",L"Application Audio",L"Recorder",L"Broadcasting",L"Settings"};
const wchar_t* sources[]={L"Microphone",L"Input 2",L"Input 3",L"Input 4",L"Soundboard",L"Application audio"};
const wchar_t* buses[]={L"Main",L"Monitor",L"Auxiliary A",L"Auxiliary B"};
const wchar_t* stages[]={L"Isolation",L"Voice mask",L"Equalizer",L"Filters",L"Compressor",L"Reverb",L"Limiter"};
struct Position {HWND window;int x,y,w,h;};
struct App;
LRESULT CALLBACK skinControl(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
void makeFonts(App&);
struct Card {int x,y,w,h;};
struct App {
    std::unique_ptr<MixerCore> core=std::make_unique<MixerCore>();
    AudioHost audio{*core};Worker control,files;Recorder recorder{*core,files};Broadcaster broadcast{*core};Session session;
    HWND window=nullptr,pane=nullptr,statusLabel=nullptr,startButton=nullptr,metrics=nullptr,recordStatus=nullptr,broadcastStatus=nullptr;
    HFONT font=nullptr,titleFont=nullptr,smallFont=nullptr,sectionFont=nullptr,monoFont=nullptr;
    HWND muteButton=nullptr,deafenButton=nullptr,wave=nullptr,broadcastURL=nullptr;
    std::vector<Card> cards; std::unique_ptr<glass::Buffer> paneBackground,windowBackground;
    std::array<float,256> waveform{};size_t waveformIndex=0;
    std::array<std::array<std::wstring,23>,6> effectDraft{};int builtPage=-1,builtSource=0;
    int effectBypass=0;
    int layoutWidth=0,layoutHeight=0,smokeStep=0;bool highContrast=false,reduceMotion=false,inResize=false;
    void paintBackdrop(HWND,HDC);void controlBackdrop(HWND,HDC);void invalidateBackgrounds();
    void captureDraft();void visualSmoke();void applyPreferences();
    void card(int x,int y,int w,int h){cards.push_back({x,y+100,w,h});contentHeight=std::max(contentHeight,y+100+h+24);}
    void section(const std::wstring& s,int x,int y,int w){auto h=label(s,x,y,w,26);SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(sectionFont),FALSE);}
    void caption(const std::wstring& s,int x,int y,int w){auto h=label(s,x,y,w,24);SetPropW(h,L"NoirMuted",HANDLE(1));SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(smallFont),FALSE);}
    std::wstring deviceName(const std::string& id)const{for(auto& d:devices)if(utf8(d.id)==id)return d.name;return id.empty()?L"Not connected":L"Unavailable device";}HBRUSH pageBrush=CreateSolidBrush(background),fieldBrush=CreateSolidBrush(surface);
    UINT dpi=96;int page=0,scroll=0,contentHeight=0,nextId=1000,fxSource=0,selectedPad=0,fxStage=0;bool building=false,dirty=false,recordPending=false,audioStopPending=false,initialized=false,testMode=false;int smokePage=0;std::atomic<bool> closing{false};
    std::vector<Position> positions;std::vector<HWND> nav;std::vector<Endpoint> devices;std::vector<Program> processes;uint32_t selectedProcess=0;
    std::unordered_map<int,std::function<void()>> commands;std::unordered_map<HWND,std::function<void(int)>> sliders;std::vector<std::pair<HWND,int>> meters;
    std::filesystem::path directory,clipsFolder,takesFolder;std::wstring notice=L"Loading your studio…";BroadcastConfig broadcastConfig;
    std::array<HWND,23> fxFields{};HWND orderList=nullptr;
    int px(int n)const{return MulDiv(n,dpi,96);}int logical(int n)const{return MulDiv(n,96,dpi);}
    int width()const{RECT r{};GetClientRect(pane,&r);return logical(r.right);}
    void tell(const std::string& value){notice=wide(value);if(statusLabel)SetWindowTextW(statusLabel,notice.c_str());}
    void onUI(std::function<void()> f){if(closing)return;auto task=new std::function<void()>(std::move(f));if(!PostMessageW(window,completeMessage,0,reinterpret_cast<LPARAM>(task)))delete task;}
    void job(std::function<void()> work,std::function<void()> success={}){control.post([this,work=std::move(work),success=std::move(success)]{try{work();if(success)onUI(success);}catch(const std::exception&e){std::string error=e.what();onUI([this,error]{tell(error);recordPending=false;});}});}
    void save(){dirty=true;}
    void persist(){if(!dirty)return;dirty=false;auto data=session.serialize();auto path=directory/L"session.noirwin";files.post([this,data,path]{try{atomicText(path,data);}catch(const std::exception&e){auto message=std::string(e.what());onUI([this,message]{tell(message);});}});}
    std::filesystem::path takePath(const wchar_t* kind){return takesFolder/(std::wstring(L"NOIR_")+kind+L"_"+guidName()+L".wav");}
    static std::wstring value(HWND h){int n=GetWindowTextLengthW(h);std::wstring s(n+1,L'\0');GetWindowTextW(h,s.data(),n+1);s.resize(n);return s;}
    HWND add(const wchar_t* cls,const std::wstring& title,int x,int y,int w,int h,DWORD style=0,int id=0){auto handle=CreateWindowExW(0,cls,title.c_str(),WS_CHILD|WS_VISIBLE|style,px(x),px(y+100-scroll),px(w),px(h),pane,reinterpret_cast<HMENU>(INT_PTR(id)),GetModuleHandleW(nullptr),nullptr);if(!handle)throw std::runtime_error("Could not create a studio control");SendMessageW(handle,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);SetWindowSubclass(handle,skinControl,1,reinterpret_cast<DWORD_PTR>(this));positions.push_back({handle,x,y+100,w,h});contentHeight=std::max(contentHeight,y+100+h+24);return handle;}
    HWND label(const std::wstring& s,int x,int y,int w,int h=24){return add(L"STATIC",s,x,y,w,h,SS_OWNERDRAW);}
    void heading(const std::wstring& s,int y){section(s,28,y,width()-56);}
    HWND button(const std::wstring& s,int x,int y,int w,std::function<void()> action){int id=nextId++;auto h=add(L"BUTTON",s,x,y,w,36,WS_TABSTOP|BS_OWNERDRAW,id);commands[id]=std::move(action);return h;}
    HWND check(const std::wstring& s,bool selected,int x,int y,int w,std::function<void(bool)> fn){int id=nextId++;auto h=add(L"BUTTON",s,x,y,w,30,WS_TABSTOP|BS_AUTOCHECKBOX,id);SetWindowTheme(h,L"",L"");SendMessageW(h,BM_SETCHECK,selected?BST_CHECKED:BST_UNCHECKED,0);commands[id]=[h,fn]{fn(SendMessageW(h,BM_GETCHECK,0,0)==BST_CHECKED);};return h;}
    HWND edit(const std::wstring& s,int x,int y,int w,bool password=false){return add(L"EDIT",s,x,y,w,31,WS_TABSTOP|ES_AUTOHSCROLL|(password?ES_PASSWORD:0),nextId++);}
    HWND combo(const std::vector<std::wstring>& items,int selected,int x,int y,int w,std::function<void(int)> fn){int id=nextId++;int oldHeight=contentHeight;auto h=add(L"COMBOBOX",L"",x,y,w,300,WS_TABSTOP|CBS_DROPDOWNLIST|CBS_HASSTRINGS|CBS_OWNERDRAWFIXED|WS_VSCROLL,id);positions.back().h=31;SetPropW(h,L"NoirDropdown",HANDLE(1));contentHeight=std::max(oldHeight,y+155);SendMessageW(h,CB_SETITEMHEIGHT,-1,px(23));for(auto& s:items)SendMessageW(h,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(s.c_str()));SendMessageW(h,CB_SETCURSEL,selected,0);commands[id]=[h,fn]{fn(int(SendMessageW(h,CB_GETCURSEL,0,0)));};return h;}
    void slider(const std::wstring& name,float v,float lo,float hi,int x,int y,int w,std::function<void(float)> fn){auto title=label(name+L"  "+number(v),x,y,w);auto h=add(TRACKBAR_CLASSW,L"",x,y+24,w,27,WS_TABSTOP|TBS_NOTICKS,nextId++);SendMessageW(h,TBM_SETRANGE,TRUE,MAKELPARAM(0,1000));SendMessageW(h,TBM_SETPOS,TRUE,int((v-lo)/(hi-lo)*1000));sliders[h]=[title,name,lo,hi,fn](int pos){float v=lo+(hi-lo)*pos/1000.f;SetWindowTextW(title,(name+L"  "+number(v)).c_str());fn(v);};}
    static std::wstring number(float f){wchar_t b[32];swprintf(b,32,L"%.2f",double(f));return b;}
    void meter(int source,int x,int y,int w){auto h=add(L"NOIRMeter",L"",x,y,w,12,0);SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));SetPropW(h,L"NoirSource",HANDLE(INT_PTR(source+1)));meters.push_back({h,source});}
    void endpoint(std::string current,bool input,int x,int y,int w,std::function<void(std::string)> fn){std::vector<std::wstring> titles{L"Not connected"};std::vector<std::string> ids{std::string()};int selected=0;for(auto& d:devices)if(d.input==input){ids.push_back(utf8(d.id));titles.push_back(d.name+(d.defaultDevice?L" · Default":L""));if(ids.back()==current)selected=int(ids.size())-1;}if(!current.empty()&&!selected){ids.push_back(current);titles.push_back(L"Unavailable device — select a replacement");selected=int(ids.size())-1;}combo(titles,selected,x,y,w,[fn,ids](int i){if(i>=0&&size_t(i)<ids.size())fn(ids[i]);});}
    std::filesystem::path fileDialog(bool saveFile,const wchar_t* filter,const wchar_t* extension,const wchar_t* initial=L""){std::array<wchar_t,32768> path{};wcsncpy(path.data(),initial,path.size()-1);OPENFILENAMEW of{};of.lStructSize=sizeof(of);of.hwndOwner=window;of.lpstrFile=path.data();of.nMaxFile=DWORD(path.size());of.lpstrFilter=filter;of.lpstrDefExt=extension;of.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|(saveFile?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);return (saveFile?GetSaveFileNameW(&of):GetOpenFileNameW(&of))?std::filesystem::path(path.data()):std::filesystem::path();}
    bool routingEditable(){if(audio.state==AudioState::Running||audio.state==AudioState::Starting){tell("Stop audio before changing devices or the capture source.");buildPage();return false;}return true;}
    DeviceConfig configuration(){DeviceConfig c;c.clock=wide(session.clock);c.loopback=wide(session.loopback);c.process=selectedProcess;for(int i=0;i<4;++i){c.inputs[i]=wide(session.channels[i].device);c.inputPairs[i]=session.channels[i].pair;c.outputs[i]=wide(session.buses[i].device);c.outputPairs[i]=session.buses[i].pair;}return c;}
    void toggleAudio(){
        if(!initialized){tell("The studio is still loading. Please wait.");return;}
        if(audioStopPending||audio.state==AudioState::Stopping)return;
        if(audio.state==AudioState::Running||audio.state==AudioState::Starting){
            audioStopPending=true;
            tell("Stopping audio…");
            audio.requestStop();broadcast.requestStop();
            control.post([this]{
                std::string result;
                try{result=stopAudioAndFinalizeTake(recorder,[this]{audio.stop();broadcast.stop();});}
                catch(const std::exception& e){result=std::string("Could not stop audio: ")+e.what();}
                onUI([this,result=std::move(result)]{audioStopPending=false;tell(result);});
            });
        }else{auto c=configuration();tell("Starting audio…");job([this,c]{audio.start(c);});}
    }
    void toggleRecord(){if(recordPending||audioStopPending)return;if(recorder.recording){recorder.stop();tell("Finishing recording…");}else if(!core->running)tell("Start audio before recording.");else{recordPending=true;auto p=takePath(L"take");recorder.start(p);tell("Starting recording…");}}
    void replay(){if(core->running)recorder.saveReplay(takePath(L"replay"),session.replaySeconds);else tell("Start audio to fill the replay buffer.");}
    void action(int i){if(i==0)toggleAudio();if(i==1){session.channels[0].mute=!session.channels[0].mute;core->channels[0].mute=session.channels[0].mute;save();tell(session.channels[0].mute?"Microphone muted":"Microphone unmuted");}if(i==2){session.buses[1].mute=!session.buses[1].mute;core->busMute[1]=session.buses[1].mute;save();tell(session.buses[1].mute?"Monitor deafened":"Monitor enabled");}if(i==3)toggleRecord();if(i==4)replay();}
    void shortcuts(){for(int i=0;i<5;++i)UnregisterHotKey(window,700+i);if(!session.globalHotkeys)return;for(int i=0;i<5;++i){auto k=session.shortcuts[i];if(!RegisterHotKey(window,700+i,k.modifiers|MOD_NOREPEAT,k.key)){for(int j=0;j<=i;++j)UnregisterHotKey(window,700+j);session.globalHotkeys=false;tell("A shortcut is in use by another app. Local shortcuts remain available.");save();return;}}}
    void refresh(){tell("Refreshing audio devices…");job([this]{auto list=endpoints();auto apps=programs();onUI([this,list=std::move(list),apps=std::move(apps)]{devices=list;processes=apps;if(session.clock.empty())for(auto& d:devices)if(!d.input&&d.defaultDevice){session.clock=utf8(d.id);save();break;}buildPage();tell("Devices refreshed. Choose inputs and destinations in Routing.");});});}
    void initialize(){directory=testMode?std::filesystem::temp_directory_path()/(L"NOIR-UI-test-"+guidName()):dataDirectory();clipsFolder=directory/L"Clips";takesFolder=directory/L"Recordings";std::filesystem::create_directories(clipsFolder);std::filesystem::create_directories(takesFolder);job([this]{Session loaded;std::string warning;auto p=directory/L"session.noirwin";if(std::filesystem::exists(p)){try{loaded=Session::parse(readText(p));}catch(const std::exception&e){warning=std::string("Saved session could not be loaded: ")+e.what();}}loaded.apply(*core);core->recordSource=loaded.recordSource;for(int i=0;i<48;++i)if(!loaded.clips[i].file.empty()){try{auto samples=decodeAudio(clipsFolder/wide(loaded.clips[i].file));if(core->loadClip(i,samples.data(),samples.size())!=0)throw std::runtime_error("Soundboard memory limit");}catch(...){warning="Some saved clips are missing or could not be decoded. Replace them in Soundboard.";loaded.clips[i].file.clear();loaded.clips[i].name.clear();}}
        auto list=endpoints();auto apps=programs();onUI([this,loaded,list,apps,warning]{session=loaded;devices=list;processes=apps;initialized=true;broadcastConfig.encoder=wide(session.encoder);if(session.clock.empty())for(auto&d:devices)if(!d.input&&d.defaultDevice){session.clock=utf8(d.id);break;}if(!session.setupComplete){page=2;tell("Welcome. Choose your microphone, an output clock, and a Main destination. Audio starts only when you press Start.");}else tell(warning.empty()?"Studio ready. Audio is stopped.":warning);shortcuts();buildPage();});});
    }
    void clearPage(){building=true;captureDraft();SendMessageW(pane,WM_SETREDRAW,FALSE,0);for(auto& p:positions)DestroyWindow(p.window);positions.clear();cards.clear();commands.clear();sliders.clear();meters.clear();fxFields.fill(nullptr);orderList=nullptr;wave=broadcastURL=nullptr;metrics=recordStatus=broadcastStatus=nullptr;contentHeight=0;nextId=1000;}
    void buildPage();void overview();void mixer();void routing();void effects();void soundboard();void capture();void recording();void broadcasting();void settings();bool applyEffectFields();void applyEffects();void importClip();void loadSession();void saveSession();
    void scrollTo(int value){RECT r{};GetClientRect(pane,&r);scroll=std::clamp(value,0,std::max(0,contentHeight-logical(r.bottom)));auto batch=BeginDeferWindowPos(int(positions.size()));for(auto&p:positions)batch=DeferWindowPos(batch,p.window,nullptr,px(p.x),px(p.y-scroll),px(p.w),px(GetPropW(p.window,L"NoirDropdown")?300:p.h),SWP_NOZORDER|SWP_NOACTIVATE);if(batch)EndDeferWindowPos(batch);SCROLLINFO si{sizeof(si),SIF_RANGE|SIF_PAGE|SIF_POS,0,px(contentHeight)-1,UINT(r.bottom),px(scroll),0};SetScrollInfo(pane,SB_VERT,&si,TRUE);paneBackground.reset();RedrawWindow(pane,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);}
    void navigate(int index){if(index<0||index>8)return;page=index;scroll=0;buildPage();SetWindowTextW(pane,sections[page]);for(int i=0;i<9;++i){std::wstring name=sections[i];if(i==page)name+=L", selected";SetWindowTextW(nav[i],name.c_str());}invalidateBackgrounds();}
    void layout(){RECT r{};GetClientRect(window,&r);MoveWindow(pane,px(230),px(92),std::max(1L,r.right-px(246)),std::max(1L,r.bottom-px(152)),FALSE);MoveWindow(statusLabel,px(258),r.bottom-px(44),r.right-px(350),px(28),FALSE);MoveWindow(startButton,r.right-px(178),px(22),px(140),px(42),FALSE);MoveWindow(muteButton,r.right-px(270),px(25),px(36),px(36),FALSE);MoveWindow(deafenButton,r.right-px(228),px(25),px(36),px(36),FALSE);for(int i=0;i<9;++i){int y=132+i*41+(i>=6?34:0)+(i>=8?20:0);MoveWindow(nav[i],px(20),px(y),px(184),px(38),FALSE);}if(!inResize&&layoutWidth!=r.right){layoutWidth=r.right;buildPage();}else scrollTo(scroll);layoutHeight=r.bottom;invalidateBackgrounds();}
    void timer(){if(testMode&&initialized){visualSmoke();return;}static int tick=0;if(++tick%20==0)control.post([this]{core->collect();});if(dirty)persist();auto state=audio.state.load();SetWindowTextW(startButton,audioStopPending||state==AudioState::Stopping?L"Stopping…":state==AudioState::Starting?L"Starting…":state==AudioState::Running?L"Stop audio":L"Start audio");if(recordPending&&(recorder.recording||recorder.status().find("Ready to record.")==std::string::npos))recordPending=false;for(auto [h,s]:meters){float peak=s<6?core->channels[s].meter.peak.load():core->meters[s-6].peak.load();SetPropW(h,L"NoirPeak",HANDLE(INT_PTR(int(std::clamp<double>((20*log10(std::max(peak,.000001f))+60)/60,0.,1.)*1000))));InvalidateRect(h,nullptr,FALSE);}if(metrics){std::wstring text=L"WASAPI · 48 kHz stereo\r\n"+wide(audio.status())+L"\r\nCallbacks  "+std::to_wstring(audio.callbacks.load())+L"    CPU budget  "+number(float(core->load.load()*100))+L"%\r\nBuffer overruns  "+std::to_wstring(core->overruns.load())+L"    Device discontinuities  "+std::to_wstring(audio.discontinuities.load());SetWindowTextW(metrics,text.c_str());}if(recordStatus)SetWindowTextW(recordStatus,(wide(recorder.status())+L"\r\nRecorded "+std::to_wstring(recorder.frames.load()/Rate)+L" seconds").c_str());if(broadcastStatus)SetWindowTextW(broadcastStatus,wide(broadcast.status()).c_str());float sample;while(core->waveform.pop(sample)){waveform[waveformIndex++%waveform.size()]=sample;}if(wave)InvalidateRect(wave,nullptr,FALSE);if(state==AudioState::Failed)tell(audio.status());}
    void close(){closing=true;KillTimer(window,1);for(int i=0;i<5;++i)UnregisterHotKey(window,700+i);persist();audio.requestStop();broadcast.requestStop();control.drain();audio.stop();broadcast.stop();recorder.stop();files.drain();MSG m;while(PeekMessageW(&m,window,completeMessage,completeMessage,PM_REMOVE))delete reinterpret_cast<std::function<void()>*>(m.lParam);DestroyWindow(window);}
    ~App(){DeleteObject(font);DeleteObject(titleFont);DeleteObject(smallFont);DeleteObject(sectionFont);DeleteObject(monoFont);DeleteObject(pageBrush);DeleteObject(fieldBrush);}
};
#include "StudioPages.inc"
bool App::applyEffectFields(){auto next=session.channels[fxSource].effect;try{for(int i=0;i<23;++i){if(i==Bypass){next.p[i]=float(effectBypass);continue;}if(i==Isolation||i==Mask||i==Room||i==EQOn||i==KeepPitch){next.p[i]=float(SendMessageW(fxFields[i],CB_GETCURSEL,0,0))-((i==Mask||i==Room)?1.f:0.f);continue;}auto s=utf8(value(fxFields[i]));size_t used=0;next.p[i]=std::stof(s,&used);if(used!=s.size()||!std::isfinite(next.p[i]))throw std::runtime_error("Enter finite numeric effect values");}Session checked=session;checked.channels[fxSource].effect=next;checked.validate();session.channels[fxSource].effect=next;return true;}catch(const std::exception&e){tell(e.what());return false;}}
void App::applyEffects(){auto config=session.channels[fxSource].effect;int source=fxSource;job([this,source,config]{core->collect();core->setEffects(source,config);},[this]{tell("Effects applied with a smooth audio crossfade.");});save();}
void App::importClip(){auto path=fileDialog(false,L"Audio files\0*.wav;*.mp3;*.m4a;*.aac;*.wma;*.aif;*.aiff;*.flac\0All files\0*.*\0",nullptr);if(path.empty())return;int slot=selectedPad;auto name=path.stem().wstring();auto owned=guidName()+path.extension().wstring();auto destination=clipsFolder/owned;tell("Decoding and copying clip…");job([this,path,destination,slot,owned,name]{auto samples=decodeAudio(path);std::filesystem::copy_file(path,destination);if(core->loadClip(slot,samples.data(),samples.size())!=0){std::filesystem::remove(destination);throw std::runtime_error("Soundboard limit reached: 256 MB total, five minutes per clip");}onUI([this,slot,owned,name]{session.clips[slot].file=utf8(owned);session.clips[slot].name=utf8(name);save();buildPage();tell("Clip imported. Press its pad to play.");});});}
void App::saveSession(){auto p=fileDialog(true,L"NOIR Windows session\0*.noirwin\0",L"noirwin",L"Studio.noirwin");if(p.empty())return;auto data=session.serialize();job([p,data]{atomicText(p,data);},[this]{tell("Session exported. Clip references point to this computer’s managed Clips folder.");});}
void App::loadSession(){if(!routingEditable())return;auto path=fileDialog(false,L"NOIR Windows session\0*.noirwin\0",L"noirwin");if(path.empty())return;job([this,path]{auto next=Session::parse(readText(path));std::array<std::vector<Stereo>,48> decoded;size_t bytes=0;for(int i=0;i<48;++i)if(!next.clips[i].file.empty()){decoded[i]=decodeAudio(clipsFolder/wide(next.clips[i].file));bytes+=decoded[i].size()*sizeof(Stereo);if(bytes>256*1024*1024)throw std::runtime_error("Session clips exceed the 256 MB limit");}for(int i=0;i<48;++i)core->unloadClip(i);for(int i=0;i<48;++i)if(!decoded[i].empty())core->loadClip(i,decoded[i].data(),decoded[i].size());next.apply(*core);core->recordSource=next.recordSource;onUI([this,next]{session=next;shortcuts();save();buildPage();tell("Session loaded. Audio remains stopped.");});});}
#include "StudioRendering.inc"
