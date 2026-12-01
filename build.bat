@echo off
setlocal
if not exist obj mkdir obj
if not exist build mkdir build

echo [1/10] minhook buffer.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\buffer.c -o obj\buffer.o || goto :err
echo [2/10] minhook hook.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\hook.c -o obj\hook.o || goto :err
echo [3/10] minhook trampoline.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\trampoline.c -o obj\trampoline.o || goto :err
echo [4/10] hde64.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\hde\hde64.c -o obj\hde64.o || goto :err

echo [5/10] imgui core
g++ -O2 -Ivendor\imgui -c vendor\imgui\imgui.cpp -o obj\imgui.o || goto :err
echo [6/10] imgui draw + tables + widgets
g++ -O2 -Ivendor\imgui -c vendor\imgui\imgui_draw.cpp -o obj\imgui_draw.o || goto :err
g++ -O2 -Ivendor\imgui -c vendor\imgui\imgui_tables.cpp -o obj\imgui_tables.o || goto :err
g++ -O2 -Ivendor\imgui -c vendor\imgui\imgui_widgets.cpp -o obj\imgui_widgets.o || goto :err
echo [7/10] imgui backends (dx11 + win32)
g++ -O2 -Ivendor\imgui -Ivendor\imgui\backends -c vendor\imgui\backends\imgui_impl_dx11.cpp -o obj\imgui_impl_dx11.o || goto :err
g++ -O2 -Ivendor\imgui -Ivendor\imgui\backends -c vendor\imgui\backends\imgui_impl_win32.cpp -o obj\imgui_impl_win32.o || goto :err

echo [8/10] executor.dll
rem --exclude-all-symbols: MinGW's default exports *every* symbol, which puts
rem every mangled name plus the image's own file name into the export table.
g++ -O2 -shared -static -static-libgcc -static-libstdc++ -s -Wl,--exclude-all-symbols ^
    -Ivendor\minhook\include -Ivendor\imgui -Ivendor\imgui\backends -Iexecutor ^
    executor\dllmain.cpp executor\env.cpp executor\rbx.cpp executor\sigs.cpp ^
    executor\drhook.cpp executor\overlay.cpp ^
    obj\buffer.o obj\hook.o obj\trampoline.o obj\hde64.o ^
    obj\imgui.o obj\imgui_draw.o obj\imgui_tables.o obj\imgui_widgets.o ^
    obj\imgui_impl_dx11.o obj\imgui_impl_win32.o ^
    -o build\executor.dll -lpsapi -ld3d11 -ldxgi -ld3dcompiler -ldwmapi -lgdi32 || goto :err

echo [9/10] kdutil.o
g++ -O2 -Idriver -c driver\kdutil.cpp -o obj\kdutil.o || goto :err

echo [10/10] zaka-injector.exe
windres injector/zaka-injector.rc -O coff -o obj/injector_manifest.o || goto :err
g++ -O2 -municode -static -o build\zaka-injector.exe ^
    injector\main.cpp injector\manualmap.cpp obj\kdutil.o obj\injector_manifest.o ^
    -lntdll || goto :err

echo.
echo   OK  -^>  build\executor.dll  +  build\zaka-injector.exe
goto :eof

:err
echo.
echo   BUILD FAILED
exit /b 1
