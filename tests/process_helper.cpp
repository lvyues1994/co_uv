#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <uv.h>
#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif
int main(int argc,char** argv) {
 if(argc<2)return 2;
 std::string mode{argv[1]};
 if(mode=="exit")return argc>2 ? std::atoi(argv[2]) : 0;
 if(mode=="sleep") {
  double seconds=argc>2 ? std::atof(argv[2]) : 30;
  std::this_thread::sleep_for(std::chrono::duration<double>{seconds});return 0;
 }
 if(mode=="echo"){
#ifdef _WIN32
  if(_setmode(_fileno(stdout), _O_BINARY) == -1) return 3;
#endif
  std::cout<<(argc>2 ? argv[2] : "")<<'\n';return 0;
 }
 if(mode=="duplex"){std::cout<<std::string(131072,'o')<<std::flush;std::cerr<<std::string(131072,'e')<<std::flush;std::cout<<std::cin.rdbuf();return 0;}
 if(mode=="cat"){std::cout<<std::cin.rdbuf();return 0;}
 if(mode=="envcwd") {
  char cwd[4096];std::size_t n=sizeof cwd;
  if(uv_cwd(cwd,&n)<0)return 3;
  std::string value(128, '\0');
  std::size_t size = value.size();
  int status = uv_os_getenv("UVCO_TEST", &value[0], &size);
  if (status == UV_ENOBUFS) {
   value.resize(size);
   status = uv_os_getenv("UVCO_TEST", &value[0], &size);
  }
  if (status != 0 && status != UV_ENOENT) return 3;
  if (status == 0) std::cout << value.c_str();
  std::cout << ':' << cwd;
  return 0;
 }
 return 2;
}
