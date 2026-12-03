#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#include <co2/co2.hpp>
#include "test.hpp"
#include "uvco/process/capture.hpp"
#include "uvco/core/run.hpp"
namespace {int groupCalls=0;bool reapedWindow=false;int spawnFaultMode=0;uv_pid_t leakedActivePid=0;}
extern "C" int __real_waitid(idtype_t,id_t,siginfo_t*,int);
extern "C" int __wrap_waitid(idtype_t type,id_t id,siginfo_t* info,int flags) {
 if(reapedWindow){errno=ECHILD;return -1;}return __real_waitid(type,id,info,flags);
}
extern "C" int __real_uv_kill(int,int);
extern "C" int __wrap_uv_kill(int pid,int signal) {
 if(pid<0){++groupCalls;return 0;}return __real_uv_kill(pid,signal);
}
extern "C" int __real_kill(pid_t,int);
extern "C" int __wrap_kill(pid_t pid,int signal) {
 if(pid<0){++groupCalls;return 0;}return __real_kill(pid,signal);
}
extern "C" int __real_uv_spawn(uv_loop_t*,uv_process_t*,uv_process_options_t const*);
extern "C" int __wrap_uv_spawn(uv_loop_t* loop,uv_process_t* handle,uv_process_options_t const* options) {
 int const r=__real_uv_spawn(loop,handle,options);
 if(spawnFaultMode==1 && r<0) {
  // Simulate libuv 1.40-1.43: child failed exec and was already waitpid()-reaped,
  // handle is initialized but inactive, yet handle->pid was populated (> 0).
  handle->pid=::getpid();
 } else if(spawnFaultMode==2 && r==0) {
  // Simulate post-uv__handle_start failure (e.g. uv__process_open_stream error):
  // child is alive and handle is active, but uv_spawn returns an error code.
  leakedActivePid=handle->pid;
  return UV_EMFILE;
 }
 return r;
}
namespace {
auto wait(uvco::Process& p) CO2_BEG(co2::Task<>,(p),uvco::Result<uvco::ExitStatus> status;) {
 CO2_AWAIT_SET(status,p.wait());CHECK(status);
} CO2_END
}
TEST_CASE("capture group cancel rejects libuv reap-before-exit-callback window") {
 uvco::Loop loop;uvco::CaptureOptions io;io.cancel=uvco::CaptureCancel::killGroup;
 uvco::detail::CaptureState state{loop,io};uvco::ProcessOptions options;
 options.file=UVCO_TEST_PROCESS_HELPER;options.args={"sleep","30"};options.privateGroup=true;
 auto child=uvco::spawn(loop,options);CHECK(child);state.proc=std::move(*child);
 reapedWindow=true;state.interrupt();reapedWindow=false;
 int observed=groupCalls;CHECK(state.proc.kill(SIGTERM));uvco::run(loop,wait(state.proc));
 CHECK(observed==0);
}
TEST_CASE("spawn failure only kills/abandons active handles (libuv 1.40-1.43 inactive pid regression)") {
 {
  uvco::Loop loop;
  uvco::ProcessOptions bad;
  bad.file="/no/such/uvco-libuv-140-binary";
  spawnFaultMode=1;
  auto r=uvco::spawn(loop,bad);
  spawnFaultMode=0;
  CHECK(not r && r.error()==uvco::Errc::no_such_file);
  // If spawn() checked pid > 0 instead of uv_is_active, it would SIGKILL getpid()
  // and leave an unclosed inactive handle causing ~Loop() uv_loop_close EBUSY.
 }
 {
  leakedActivePid=0;
  {
   uvco::Loop loop;
   uvco::ProcessOptions live;
   live.file=UVCO_TEST_PROCESS_HELPER;
   live.args={"sleep","30"};
   spawnFaultMode=2;
   auto r=uvco::spawn(loop,live);
   spawnFaultMode=0;
   CHECK(not r && r.error()==static_cast<uvco::Errc>(UV_EMFILE));
   CHECK(leakedActivePid>0);
  }
  int status=0;
  CHECK(::waitpid(leakedActivePid,&status,WNOHANG)==-1 && errno==ECHILD);
 }
}
UVCO_TEST_MAIN
