@echo off
setlocal

set INC=/I"deps\ffmpeg\include"
set LIBPATH=/LIBPATH:"deps\ffmpeg\lib"

cl.exe /nologo /std:c++latest /EHsc /O2 /MT /W3 /wd4996 /wd4244 /wd4267 /wd4005 ^
  /DUNICODE /D_UNICODE /DNDEBUG /DWIN32 /D_WINDOWS ^
  %INC% main.cpp /c

rc.exe resources.rc

link.exe /nologo /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS ^
  %LIBPATH% /OUT:RadioTokarz.exe ^
  main.obj resources.res ^
  avcodec.lib avformat.lib avutil.lib swresample.lib ^
  d2d1.lib dwrite.lib dwmapi.lib uxtheme.lib ole32.lib comctl32.lib ^
  winmm.lib winhttp.lib ws2_32.lib ^
  mfplat.lib mf.lib mfuuid.lib strmiids.lib ^
  bcrypt.lib secur32.lib ncrypt.lib crypt32.lib ^
  zlib.lib ^
  kernel32.lib user32.lib gdi32.lib shell32.lib advapi32.lib ^
  windowscodecs.lib