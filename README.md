## Budowanie

1. Zainstaluj vcpkg:
   git clone https://github.com/microsoft/vcpkg
   .\vcpkg\bootstrap-vcpkg.bat
   .\vcpkg\vcpkg install "ffmpeg[core,avcodec,avformat,swresample]:x64-windows-static"

2. Skopiuj do deps\ffmpeg\lib:
   avcodec.lib avformat.lib avutil.lib swresample.lib zlib.lib
   z C:\vcpkg\installed\x64-windows-static\lib\

3. Skopiuj do deps\ffmpeg\include:
   foldery: libavcodec\ libavformat\ libavutil\ libswresample\ libswscale\
   pliki:   zconf.h zlib.h
   z C:\vcpkg\installed\x64-windows-static\include\

4. W x64 Native Tools Command Prompt for VS:
   build.bat