#include "shell.hpp"
#include "../terminal.hpp"
#include "../fs/fs.hpp"
#include "../process.hpp"
#include "../syscall.hpp"
#include "../memory/allocator.hpp"
#include "../signals.hpp"
#include "../drivers/vga.hpp"
#include "../net/net.hpp"
#include "../net/arp.hpp"
#include "../net/dhcp.hpp"
#include "../net/icmp.hpp"
#include "../net/dns.hpp"
#include "../net/tcp.hpp"
#include "../net/nic.hpp"
#include "../arch/x86_64/timer.hpp"
#include "../arch/x86_64/power.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/sdhci.hpp"
#include "../drivers/mouse.hpp"
#include "../posix/posix.hpp"
#include "../drivers/e1000.hpp"
#include "../auth/auth_shell.hpp"
#include "../fs/fs_shell.hpp"
#include "../tools/tools_shell.hpp"
#include "../tools/sft_shell.hpp"
#include "../tools/esh.hpp"
#include "../distro.hpp"
#include "../../../zanop-desktop-os/login/src/login_screen.hpp"
#include "../../../zanop-desktop-os/shell/src/fx.hpp"
#include "../no_gui/installer_text.hpp"
namespace {
using namespace Net;

char line[256];
char current_directory[48] = "/";
// Set by command() when it could not recognize the command; the .esh script
// interpreter uses it as the command's exit status (see execute_command_line).
bool command_failed = false;
bool equal(const char* a, const char* b) { size_t i=0; while(a[i] && b[i] && a[i]==b[i]) ++i; return a[i]==b[i]; }
size_t length(const char* text) { size_t n=0; while(text[n]) ++n; return n; }
void copy(char* out,const char* in,size_t capacity) { size_t i=0; while(i+1<capacity && in[i]) { out[i]=in[i]; ++i; } out[i]=0; }
void out(const char* text) { Terminal::write(text); }
void output(const char* text) { out(text); out("\n"); }
void resolve(const char* name,char* result,size_t capacity) {
    if(!name || !name[0]) { copy(result,current_directory,capacity); return; }
    if(name[0]=='/') { copy(result,name,capacity); return; }
    size_t i=0; const size_t cwd=length(current_directory);
    while(i<cwd && i+1<capacity) { result[i]=current_directory[i]; ++i; }
    if(cwd>1 && i+1<capacity) result[i++]='/';
    for(size_t j=0;name[j] && i+1<capacity;++j) result[i++]=name[j];
    result[i]=0;
}
void list(const char* path) {
    const size_t count=FS::directory_entry_count(path);
    FS::DirectoryEntry entry;
    for(size_t i=0;i<count;++i) if(FS::directory_entry(path,i,entry)) {
        out(entry.is_directory?"[dir] ":"      "); output(entry.name);
    }
}
// -- hidden memorial (con /user/MSCE.txt) -----------------------------------
// Frame pacing reuses the timestamp-counter delay from the desktop shell's
// fx.hpp (Zanop has no timer interrupt in the shell).
void animation_delay(unsigned ms) { desktop_shell::fx::delay_ms(ms); }
// Exact-argument gate: only the literal text below opens the memorial, so
// every other `con` invocation keeps its directory-listing behavior (and
// near-misses like /user/MSCE.tx or a trailing space stay ordinary).
bool is_memorial_target(const char* target) {
    const char* magic = "/user/MSCE.txt";
    size_t i=0;
    while(magic[i]) { if(target[i]!=magic[i]) return false; ++i; }
    return target[i]=='\0';
}
// A short, paced reveal in memory of John Admans' grandfather, who passed
// away on December 1. Deliberately absent from the help output; the total
// stays well under two seconds so the shell is never blocked for long.
void memorial_screen() {
    static const char* const rows[] = {
        "   .  .  .",
        "  .       .",
        " .  REST   .",
        " .   IN    .",
        " .  PEACE  .",
        "  .       .",
        " ",
        "John Admans' Grandpa",
        "Since December 1",
    };
    for(size_t i=0;i<sizeof(rows)/sizeof(rows[0]);++i) {
        output(rows[i]);
        animation_delay(120);
    }
    animation_delay(600);
}
void number(unsigned value) { char digits[12]; size_t n=0; do { digits[n++]=static_cast<char>('0'+value%10); value/=10; } while(value && n<sizeof(digits)); while(n) Terminal::put(digits[--n]); }
char* ip_string(uint32_t ip) { static char buf[16]; char* p=buf; unsigned o[4]={ (ip>>24)&0xFF,(ip>>16)&0xFF,(ip>>8)&0xFF,ip&0xFF }; for(int i=0;i<4;++i){ unsigned v=o[i]; if(v>=100){*p++='0'+v/100; v%=100;} if(v>=10){*p++='0'+v/10; v%=10;} *p++='0'+v; if(i<3)*p++='.'; } *p=0; return buf; }
bool parse_ip(const char* text, uint32_t& out) { unsigned parts[4]; size_t part=0; unsigned value=0; bool digits=false; for(size_t i=0;;++i){ char c=text[i]; if(c>='0'&&c<='9'){ value=value*10+(unsigned)(c-'0'); if(value>255) return false; digits=true; } else if(c=='.'||c=='\0'){ if(!digits||part>3) return false; parts[part++]=value; value=0; digits=false; if(c=='\0') break; } else return false; } if(part!=4) return false; out=(parts[0]<<24)|(parts[1]<<16)|(parts[2]<<8)|parts[3]; return true; }
bool strncmp_c(const char* a, const char* b, size_t n) { size_t i=0; while(i<n && a[i] && a[i]==b[i]) ++i; return i==n; }
// frt syntax: frt -i -p <packets> <ip>  (COMMANDLIST.md, Networking)
bool parse_frt(const char* text, uint32_t& out_ip, long& out_packets) {
    while(*text==' ') ++text;
    if(strncmp_c(text,"-i -p ",6)) { text+=6; }
    else if(strncmp_c(text,"-i ",3)) { text+=3; }   // tolerate missing -p
    else return false;
    while(*text==' ') ++text;
    long packets=0; bool digits=false;
    while(*text>='0'&&*text<='9'){ packets=packets*10+(*text-'0'); if(packets>999) return false; ++text; digits=true; }
    if(!digits) { packets=4; } else { while(*text==' ') ++text; }
    if(*text=='\0') return false;
    out_packets=packets;
    return parse_ip(text,out_ip);
}
int execute_esh_script(int argc, const char* const* argv);
void command() {
    size_t start=0; while(line[start]==' ') ++start;
    if(!line[start]) return;
    const auth_shell::Result auth_result = auth_shell::run(line+start, output);
    if(auth_result.logout_requested) { login_screen::request_relogin(); return; }
    if(auth_result.handled) return;
    // fsinfo / mount <disk> / fcheck <disk> / makefs --type|-r <disk> (COMMANDLIST.md)
    const fs_shell::Result fs_result = fs_shell::run(line+start, output);
    if(fs_result.root_changed) copy(current_directory,"/",sizeof(current_directory));
    if(fs_result.handled) return;
    // Shared package-management commands (also used by ZDOS's legacy shell).
    if(sft_shell::run(line+start, output).handled) return;
    // ld / make / py / java: the in-kernel developer tools (COMMANDLIST.md),
    // shared with the ZDOS shell (see src/tools/tools_shell.cpp).
    if(tools_shell::run(line+start, out, current_directory).handled) return;
    if(equal(line+start,"help")) { output("commands: install chd con cre cre dir del [--dir] cat write pwd lis app frt -i -p <pkts> <ip> icom --list|--ip --view|--ip --add <ip> curl --int <url> sy stat sy drivers sy tsk [--end] ps free fsinfo mount <disk> fcheck <disk> makefs -r <disk> umount sdown clear echo usr lg help"); return; }
    // install: run the text-mode Setup screen (COMMANDLIST.md, System).
    if(equal(line+start,"install")) { no_gui_installer::run_text_installer(); return; }
    if(equal(line+start,"pwd")) { output(current_directory); return; }
    if(equal(line+start,"ls") || equal(line+start,"con")) { list(current_directory); return; }
    if(line[start]=='l' && line[start+1]=='s' && line[start+2]==' ') { char path[48]; resolve(line+start+3,path,sizeof(path)); list(path); return; }
    // con <path>: list the contents of a directory (COMMANDLIST.md)
    if(strncmp_c(line+start,"con ",4)) {
        // Hidden memorial: exact argument only; everything else is a normal
        // directory listing.
        if(is_memorial_target(line+start+4)) { memorial_screen(); return; }
        char path[48]; resolve(line+start+4,path,sizeof(path)); list(path); return;
    }
    if(equal(line+start,"cd") || equal(line+start,"chd")) { copy(current_directory,"/",sizeof(current_directory)); return; }
    // chd <path>: move into the next directory (COMMANDLIST.md)
    if(strncmp_c(line+start,"chd ",4)) {
        char path[48]; resolve(line+start+4,path,sizeof(path));
        if(line[start+4]=='.' && line[start+5]=='.') {
            size_t n=length(current_directory);
            while(n>1 && current_directory[n-1]!='/') --n;
            if(n>1) --n;
            current_directory[n]=0;
        } else if(FS::is_directory(path)) copy(current_directory,path,sizeof(current_directory));
        else output("chd: not a directory");
        return;
    }
    if(line[start]=='c' && line[start+1]=='d' && line[start+2]==' ') {
        char path[48]; resolve(line+start+3,path,sizeof(path));
        if(line[start+3]=='.' && line[start+4]=='.') {
            size_t n=length(current_directory);
            while(n>1 && current_directory[n-1]!='/') --n;
            if(n>1) --n;
            current_directory[n]=0;
        } else if(FS::is_directory(path)) copy(current_directory,path,sizeof(current_directory));
        else output("cd: not a directory");
        return;
    }
    if(line[start]=='e' && line[start+1]=='c' && line[start+2]=='h' && line[start+3]=='o' && line[start+4]==' ') { output(line+start+5); return; }
    if(line[start]=='c' && line[start+1]=='a' && line[start+2]=='t' && line[start+3]==' ') { char path[48]; resolve(line+start+4,path,sizeof(path)); const char* content=FS::read_file(path); if(content) output(content); else output("cat: file not found"); return; }
    if(line[start]=='m' && line[start+1]=='k' && line[start+2]=='d' && line[start+3]=='i' && line[start+4]=='r' && line[start+5]==' ') { char path[48]; resolve(line+start+6,path,sizeof(path)); output(FS::create_directory(path)?"created":"mkdir failed"); return; }
    if(line[start]=='t' && line[start+1]=='o' && line[start+2]=='u' && line[start+3]=='c' && line[start+4]=='h' && line[start+5]==' ') { char path[48]; resolve(line+start+6,path,sizeof(path)); output(FS::create_file(path,"")?"created":"touch failed"); return; }
    // cre / cre dir: create a file / directory (COMMANDLIST.md)
    if(strncmp_c(line+start,"cre dir ",8)) { char path[48]; resolve(line+start+8,path,sizeof(path)); output(FS::create_directory(path)?"created":"cre dir failed"); return; }
    if(strncmp_c(line+start,"cre ",4)) { char path[48]; resolve(line+start+4,path,sizeof(path)); output(FS::create_file(path,"")?"created":"cre failed"); return; }
    if(line[start]=='r' && line[start+1]=='m' && line[start+2]==' ') { char path[48]; resolve(line+start+3,path,sizeof(path)); output(FS::remove_file(path)?"removed":"rm failed"); return; }
    if(line[start]=='r' && line[start+1]=='m' && line[start+2]=='d' && line[start+3]=='i' && line[start+4]=='r' && line[start+5]==' ') { char path[48]; resolve(line+start+6,path,sizeof(path)); output(FS::remove_directory(path)?"removed":"rmdir failed"); return; }
    // del [--dir]: remove a file / directory (COMMANDLIST.md)
    if(strncmp_c(line+start,"del --dir ",10)) { char path[48]; resolve(line+start+10,path,sizeof(path)); output(FS::remove_directory(path)?"removed":"del --dir failed"); return; }
    if(strncmp_c(line+start,"del ",4)) { char path[48]; resolve(line+start+4,path,sizeof(path)); output(FS::remove_file(path)?"removed":"del failed"); return; }
    if(line[start]=='w' && line[start+1]=='r' && line[start+2]=='i' && line[start+3]=='t' && line[start+4]=='e' && line[start+5]==' ') {
        const char* args=line+start+6; size_t n=0; while(args[n] && args[n]!=' ') ++n;
        if(!args[n]) { output("usage: write <file> <text>"); return; }
        char name[48]; size_t k=n<sizeof(name)-1?n:sizeof(name)-1; for(size_t i=0;i<k;++i) name[i]=args[i]; name[k]=0;
        char path[48]; resolve(name,path,sizeof(path)); const char* text=args+n+1;
        output(FS::write_file(path,reinterpret_cast<const uint8_t*>(text),length(text))?"written":"write failed"); return;
    }
    if(equal(line+start,"ps")) { Process::ProcessInfo info; for(size_t i=0;Process::info(i,info);++i) { number(info.pid); out(" "); output(info.name); } return; }
    // sy stat / sy tsk: system stats / task manager (COMMANDLIST.md)
    if(equal(line+start,"sy stat")) {
        out("heap free: "); number(static_cast<unsigned>(Memory::free_bytes())); out(" bytes; fs free: "); number(static_cast<unsigned>(FS::free_bytes())); output(" bytes");
        out("heap size: "); number(static_cast<unsigned>(Memory::heap_size())); out(" of "); number(static_cast<unsigned>(Memory::heap_capacity())); output(" bytes");
        out("nic: ");
        if (nic_present()) {
            out(nic_name()); out(" ("); out(nic_driver()); output(")");
        } else {
            output("none");
        }
        return;
    }
    if(equal(line+start,"sy drivers")) {
        output("PS/2 keyboard driver: built in");
        output(Drivers::Mouse::is_available()
            ? "PS/2 mouse: detected" : "PS/2 mouse: not detected");
        out("ATA devices: ");
        number(static_cast<unsigned>(Drivers::ATA::device_count()));
        output("");
        out("SDHCI cards: ");
        number(static_cast<unsigned>(Drivers::SDHCI::device_count()));
        output("");
        out("Network interfaces: ");
        number(static_cast<unsigned>(Net::nic_count()));
        output("");
        for(size_t i=0;i<Net::nic_count();++i) {
            const Net::Nic* nic=Net::nic_by_index(i);
            if(!nic) continue;
            out(nic->name ? nic->name : "?");
            out(" ("); out(nic->driver ? nic->driver : "?"); out("): ");
            output(nic->link_up && nic->link_up() ? "link up" : "link down");
        }
        if(Net::nic_count()==0) output("No network driver attached");
        return;
    }
    if(equal(line+start,"sy tsk")) { Process::ProcessInfo info; for(size_t i=0;Process::info(i,info);++i) { number(info.pid); out(" "); output(info.name); } return; }
    // zfetch: Zanop ASCII mark + system identity (COMMANDLIST.md Misc).
    if(equal(line+start,"zfetch")) {
        static const char* const logo[] = {
            "      _                _             ",
            "     | |    ___   __ _| | _____  ___ ",
            "     | |   / _ \\ \\ \\ / | |/ / _ \\ / __|",
            "     | |__| (_) | \\ V /|   <  __/ \\__ \\",
            "     |_____\\___/  \\_/ |_|\\_\\\\___||___/",
            nullptr
        };
        for(size_t i=0; logo[i]; ++i) output(logo[i]);
        out("OS:     "); output(ZANOP_DISTRO_NAME);
        out("Kernel: "); out(ZANOP_KERNEL_NAME); out(" "); output(ZANOP_KERNEL_RELEASE);
        out("Shell:  "); output("ECMXS");
        out("Uptime: "); number(static_cast<unsigned long>(Arch::Timer::ticks() / 250)); output("s");
        return;
    }
    // umount / zdisk: disk & filesystem commands (fsinfo, mount, fcheck and
    // makefs are handled by fs_shell above).
    // umount: flush and unmount the active volume (COMMANDLIST.md). For ext4
    // this stops the journal and writes the superblock, so the disk is clean.
    if(equal(line+start,"umount")) {
        if(!FS::is_mounted()) { output("umount: nothing is mounted"); return; }
        output(FS::unmount()?"unmounted; reboot or mount <disk> to use files again":"umount: flush failed (volume released anyway)");
        return;
    }
    // sdown: shut the computer down (COMMANDLIST.md, Utilities). Volumes are
    // flushed and unmounted first.
    if(equal(line+start,"sdown")) { Arch::Power::shutdown(); }
    if(equal(line+start,"zdisk")) {
        const char* args = line+start+5;
        while(*args==' ') ++args;
        if(equal(args,"list")) {
            for(size_t i=0;i<Drivers::ATA::device_count();++i) {
                const Drivers::ATA::DeviceInfo* d = Drivers::ATA::device_info(i);
                if(!d) continue;
                out("ata"); number(i); out(": ");
                number(static_cast<unsigned long>(d->sectors*512/1024/1024));
                output(" MiB");
            }
            output("(zdisk init: host-side `make mkfs-ext4-image` writes the 10G GPT image)");
            return;
        }
        output("usage: zdisk list | zdisk init <disk> 10G");
        return;
    }
    if(equal(line+start,"free")) { out("heap free: "); number(static_cast<unsigned>(Memory::free_bytes())); out(" bytes; fs free: "); number(static_cast<unsigned>(FS::free_bytes())); output(" bytes"); return; }
    if(equal(line+start,"clear")) { VGA::writer.clear_screen(); return; }
    if(equal(line+start,"icom --ip --view")) {
        out("ip: "); output(ip_string(Net::ip_address()));
        out("mask: "); output(ip_string(Net::ip_netmask()));
        out("gw: "); output(ip_string(Net::ip_gateway()));
        out("dns: "); output(ip_string(Net::ip_dns_server()));
        out("dhcp: "); output(Dhcp::state()==Dhcp::State::Bound?"bound":Dhcp::state()==Dhcp::State::Idle?"idle":"negotiating");
        return;
    }
    // frt = Fart, the ping-like command (COMMANDLIST.md: frt -i -p <packets> <ip>)
    if(line[start]=='f' && line[start+1]=='r' && line[start+2]=='t') {
        uint32_t target; long packets = 4;
        if(!parse_frt(line+start+4, target, packets)) { output("usage: frt -i -p <packets> <ip>"); return; }
        if(packets<1 || packets>16) { output("frt: packets must be 1..16"); return; }
        for(long i=0;i<packets;++i) {
            Icmp::ping(target,static_cast<uint16_t>(i),32);
            uint64_t waited=0;
            size_t before=Icmp::replies_received();
            while(waited<2000) { Net::poll(); Net::periodic(); ++waited; if(Icmp::replies_received()>before) break; }
            if(Icmp::replies_received()>before) output("reply"); else output("no reply");
        }
        return;
    }
    if(equal(line+start,"icom --list")) {
        if (!nic_present()) { output("no network device found"); return; }
        out(nic_name()); out(": "); out(nic_driver());
        out(nic_link_up() ? " link up" : " link down");
        output("");
        return;
    }
    if(line[start]=='i' && strncmp_c(line+start,"icom --ip --add ",16)) {
        uint32_t new_ip;
        if(!parse_ip(line+start+16,new_ip)) { output("usage: icom --ip --add a.b.c.d"); return; }
        Net::set_ip_config(new_ip,Net::ip_netmask(),Net::ip_gateway(),Net::ip_dns_server());
        set_ip(new_ip); announce();
        out("static ip set: "); output(ip_string(new_ip));
        return;
    }
    if(equal(line+start,"ping")) {
        uint32_t target; if(!parse_ip(line+start+5,target)) { output("usage: ping a.b.c.d"); return; }
        output("pinging...");
        for(uint16_t i=0;i<4;++i) {
            Icmp::ping(target,i,32);
            uint64_t waited=0;
            size_t before=Icmp::replies_received();
            while(waited<2000) { Net::poll(); Net::periodic(); ++waited; if(Icmp::replies_received()>before) break; }
            if(Icmp::replies_received()>before) output("reply"); else output("no reply");
        }
        return;
    }
    if(equal(line+start,"curl --int") || equal(line+start,"curl --dd")) { output("curl: not implemented yet"); return; }
    // run -s <script.esh> [args...] | run --script <script.esh> [args...]:
    // run an ECMXS shell script (.esh) with the in-kernel .esh interpreter.
    // The script's commands are ECMXS commands, executed through command().
    if(line[start]=='r' && line[start+1]=='u' && line[start+2]=='n' && line[start+3]==' ') {
        const char* rest = line+start+4;
        const char* script = nullptr;
        if(rest[0]=='-' && rest[1]=='s' && (rest[2]==' ' || rest[2]==0)) { script = rest+2; }
        else if(rest[0]=='-' && rest[1]=='-' && rest[2]=='s' && rest[3]=='c' &&
                rest[4]=='r' && rest[5]=='i' && rest[6]=='p' && rest[7]=='t' &&
                (rest[8]==' ' || rest[8]==0)) { script = rest+8; }
        if(script) {
            while(*script==' ') ++script;
            const char* argv[16];
            int argc = 0;
            char first[48]; size_t fn = 0;
            while(script[fn] && script[fn]!=' ' && fn+1<sizeof(first)) { first[fn]=script[fn]; ++fn; }
            first[fn] = 0;
            if(!first[0]) { output("usage: run -s <script.esh> [args...]"); return; }
            argv[argc++] = first;
            size_t p = fn;
            while(script[p]==' ') ++p;
            while(script[p] && argc<16) {
                argv[argc++] = script+p;
                while(script[p] && script[p]!=' ') ++p;
                while(script[p]==' ') ++p;
            }
            const int rc = execute_esh_script(argc, argv);
            (void)rc;
            command_failed = rc != 0;
            return;
        }
    }
    // run <program> [args...]: execve an ELF image from the filesystem and
    // wait for it. The child runs in its own address space (see
    // src/process_vm.cpp); its output shares this console.
    if(line[start]=='r' && line[start+1]=='u' && line[start+2]=='n' && line[start+3]==' ') {
        const char* rest = line+start+4;
        char path[48];
        size_t n = 0;
        while(rest[n] && rest[n]!=' ') ++n;
        if(n==0 || n>=sizeof(path)) { output("usage: run <program>"); return; }
        for(size_t i=0;i<n;++i) path[i]=rest[i]; path[n]=0;
        // Build argv = {path, rest-args...}.
        const char* argv[8] = {path};
        int argc = 1;
        size_t p = n;
        while(rest[p]==' ') ++p;
        while(rest[p] && argc<8) {
            argv[argc++] = rest+p;
            while(rest[p] && rest[p]!=' ') ++p;
            while(rest[p]==' ') ++p;
        }
        const posix::i64 r = posix::syscall(posix::nr::EXECVE,
                                     reinterpret_cast<posix::u64>(path),
                                     reinterpret_cast<posix::u64>(argv), 0);
        if(r < 0) { output("run: cannot execute"); return; }
        // EXECVE replaces the caller (this shell) on a real POSIX system; on
        // Zanop it spawns a child, so wait for it.
        int status = 0;
        posix::syscall(posix::nr::WAIT4, static_cast<posix::u64>(r),
                       reinterpret_cast<posix::u64>(&status), 0);
        return;
    }
    if(equal(line+start,"nslookup")) {
        char name[128]; copy(name,line+start+9,sizeof(name));
        if(!name[0]) { output("usage: nslookup <host>"); return; }
        static uint16_t qid=1;
        if(!Dns::query(name,++qid)) { output("dns: query failed"); return; }
        while(Dns::poll_result()==Dns::Result::Pending) { Net::poll(); Net::periodic(); }
        if(Dns::poll_result()==Dns::Result::Ok) { out(name); out(" -> "); output(ip_string(Dns::resolved_ip())); }
        else output("dns: lookup failed");
        return;
    }
    output("unknown command; type help");
    command_failed = true;
}

// Executes one already-expanded ECMXS command line from a .esh script. Copies
// it into the shell's line buffer (command() reads that), and turns the
// "unknown command" outcome into a non-zero exit status.
int execute_command_line(const char* text, void*)
{
    copy(line, text, sizeof(line));
    command_failed = false;
    command();
    return command_failed ? 1 : 0;
}

// Runs a .esh script on a heap stack: the interpreter recurses with the
// script's nesting while the shell runs on the kernel's boot stack.
extern "C" void zanop_call_on_stack(void* stack_top, void (*fn)(void*), void* ctx);

struct EshCall {
    int argc;
    const char* const* argv;
    int code;
};

void esh_thunk(void* p)
{
    EshCall* call = static_cast<EshCall*>(p);
    call->code = KTools::esh_main(call->argc, call->argv, out,
                                  execute_command_line, nullptr,
                                  current_directory);
}

int execute_esh_script(int argc, const char* const* argv)
{
    constexpr size_t bytes = KTools::ESH_STACK_BYTES + 32 * 1024;
    uint8_t* stack = static_cast<uint8_t*>(Memory::allocate(bytes, 16));
    if (!stack) { output("run -s: out of memory"); return 2; }
    EshCall call = {argc, argv, 0};
    zanop_call_on_stack(stack + bytes, esh_thunk, &call);
    Memory::deallocate(stack);
    return call.code;
}
}
namespace Shell {
void run() {
    Process::init(); Signals::init(); Terminal::init();
    output("Zanop terminal ready (type help)");
    fs_shell::startup_notice(output);
    while(true) {
        Net::poll();      // drain NIC receive ring into the stack
        Net::periodic();  // tick ARP/DHCP/TCP/DNS timers
        out("zanop:"); out(current_directory); out("$ ");
        const size_t count=Terminal::read_line(line,sizeof(line));
        if(count) command();
        if(login_screen::relogin_requested()) { login_screen::clear_relogin_request(); return; }
        Process::yield();
    }
}
}
