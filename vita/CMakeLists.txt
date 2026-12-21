cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()
project(vita_schermo C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Second Screen")
set(VITA_TITLEID "VSCR00001")
set(VITA_VERSION "01.00")
# the kernel module of vitacompanion (fork with vitaCompanionKernelUsbLend): its stubs, weak (the app starts without it)
set(VC_BUILD "" CACHE PATH "vitacompanion build folder (libvitacompanion_kernel_stub_weak.a)")
set(VC_INCLUDE "" CACHE PATH "vitacompanion include folder")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O2 -Wall")
add_executable(vita_schermo src/main.c)
target_include_directories(vita_schermo PRIVATE ${VC_INCLUDE})
target_link_libraries(vita_schermo
  ${VC_BUILD}/libvitacompanion_kernel_stub_weak.a
  turbojpeg
  SceDisplay_stub SceTouch_stub SceCtrl_stub SceAppMgr_stub SceKernelThreadMgr_stub SceSysmem_stub SceKernelDmacMgr_stub SceLibKernel_stub ScePower_stub)
vita_create_self(eboot.bin vita_schermo UNSAFE)
vita_create_vpk(vita_schermo.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml)
