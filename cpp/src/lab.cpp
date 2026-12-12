#include "lab.h"
#include "ui/util.h"
#include <filesystem>
#include <cstdlib>
#ifdef _WIN32
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <cerrno>
extern char **environ;
#endif
namespace fs = std::filesystem;

static int labRun(std::vector<std::string> args, std::atomic<bool>* stop)
{
#ifdef _WIN32
    std::wstring cmd;
    for (auto &arg : args) {
        if (arg.find('"') != std::string::npos) return -1;
        cmd += L"\"" + widen(arg) + L"\" ";
    }
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(widen(args.front()).c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    while (WaitForSingleObject(pi.hProcess,100)==WAIT_TIMEOUT)
        if (stop && *stop) { TerminateProcess(pi.hProcess,2); WaitForSingleObject(pi.hProcess,INFINITE); break; }
    DWORD rc=1;
    GetExitCodeProcess(pi.hProcess,&rc);
    CloseHandle(pi.hProcess);
    return (int)rc;
#else
    pid_t pid;
    std::vector<char*> argv;
    for(auto& a:args) argv.push_back(a.data());
    argv.push_back(nullptr);
    if(posix_spawnp(&pid,argv[0],nullptr,nullptr,argv.data(),environ)) return -1;
    int status;
    for (;;) {
        int n=waitpid(pid,&status,WNOHANG);
        if(n>0) break;
        if(n<0 && errno!=EINTR) return -1;
        if(stop && *stop) kill(pid,SIGTERM);
        usleep(100000);
    }
    return WIFEXITED(status)?WEXITSTATUS(status):1;
#endif
}

void analyzeLab(DecodeResult& r, const DecodeOptions& opt, const std::string& dir, bool live)
{
    if(opt.probeOnly || opt.jtesFound || (opt.cancel && *opt.cancel) || getenv("TR_NO_LAB")) return;
    try {
#ifdef _WIN32
        wchar_t exe[32768]{};
        GetModuleFileNameW(nullptr,exe,32768);
        fs::path base=fs::path(exe).parent_path();
        std::string py="python.exe";
        // Resolve only through PATH. A recording directory may contain unrelated executables.
        wchar_t pythonPath[32768]{};
        std::vector<wchar_t> envPath(32768);
        DWORD n=GetEnvironmentVariableW(L"PATH",envPath.data(),(DWORD)envPath.size());
        if(n && n<envPath.size() && SearchPathW(envPath.data(),L"python.exe",nullptr,32768,pythonPath,nullptr))
            py=narrow(pythonPath);
#else
        fs::path base=fs::exists("/proc/self/exe") ? fs::read_symlink("/proc/self/exe").parent_path() : fs::current_path();
        std::string py="python3";
#endif
        if(auto p=getenv("TR_PYTHON")) py=p;
        fs::path script=base/"tools/lab/analyze.py";
        if(!fs::exists(script)) script=base.parent_path()/"tools/lab/analyze.py";
        if(auto p=getenv("TR_LAB_SCRIPT")) script=fs::u8path(p);
        if(!fs::exists(script)) {r.log.push_back("VBI Lab unavailable: tools/lab/analyze.py missing");return;}
        const auto& g=r.geom;
        std::string kind=ends_with_i(r.path,".nicam")?"nicam":ends_with_i(r.path,".vanc")?"vanc":isDvb(r)?"ts":ends_with_i(r.path,".t42")?"t42":"analog";
        if(kind=="analog" && !g.frameBytes())return;
        if(opt.progress) opt.progress(0.99,"VBI Lab: signal measurements and data services");
        make_dirs(dir);
        std::string geometry=fmt("%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",g.pal,g.samplesPerLine,g.validSamples,g.fmt,g.linesPerFrame,g.storedPerField,g.skipLines,g.firstLine,g.tvFirst[0],g.tvFirst[1],(int)(g.lineRate*g.lineSamples+0.5));
        std::string packets=r.teletext.project.empty()?"":path_join(r.teletext.project,"stream.t42");
        if(kind=="analog" && !live) {
            auto stem=r.path.substr(0,r.path.find_last_of('.'));
            for(auto ext:{".raw.t42",".t42"}) if(exists(stem+ext) && (!exists(packets) || std::string(ext)==".raw.t42")){packets=stem+ext;break;}
        }
        if(live) packets=path_join(dir,"sample.t42");
        std::string hints;
        for(auto& l:r.lines) {
            auto k=l.kind;
            std::string tag="K";
            if (k.find("GCR")!=std::string::npos) tag="G";
            else if (k.find("VITS")!=std::string::npos) tag="T";
            else if (k.find("unknown")!=std::string::npos || k.find("data at ")!=std::string::npos || k.find("unreadable")!=std::string::npos) tag="U";
            hints+=std::to_string(l.index)+"="+tag+",";
        }
        std::string meta;
        for(auto& s:r.legacy.vits) meta+=s+"\n";
        for(auto& s:r.videocrypt) meta+=s+"\n";
        for(auto& s:r.extraVbiReport) meta+=s+"\n";
        for(auto& x:r.legacy.results) if(x.service.find("Syster")!=std::string::npos) meta+=x.service+" "+x.note+"\n";
        for(auto& x:r.xds) if(x.find("time of day ")!=std::string::npos) meta+=x+"\n";
        write_text(path_join(dir,"decoder.txt"),meta);
        int rc=labRun({py,"-I","-B","-X","utf8",script.u8string(),r.path,dir,kind,geometry,packets,hints,
                       std::to_string(opt.maxFrames),live?"live":"file"},opt.cancel);
        fs::remove(fs::u8path(path_join(dir,"decoder.txt")));
        if(rc!=0) {r.log.push_back("VBI Lab unavailable: check Python, NumPy and "+path_join(dir,"error.txt"));return;}
        const auto ipc=path_join(dir,"views.tmp");
        auto views=read_text(ipc);
        if(!views.empty()) r.labViews=split(views,'\x1f');
        fs::remove(fs::u8path(ipc));
        if (opt.log) opt.log(fmt("VBI Lab: %zu sections",r.labViews.size()));
    } catch(const std::exception& e) {r.log.push_back(std::string("VBI Lab: ")+e.what());}
}
