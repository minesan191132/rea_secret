@echo off
setlocal
if not exist obj mkdir obj
if not exist build mkdir build

echo [1/6] minhook buffer.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\buffer.c -o obj\buffer.o || goto :err
echo [2/6] minhook hook.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\hook.c -o obj\hook.o || goto :err
echo [3/6] minhook trampoline.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\trampoline.c -o obj\trampoline.o || goto :err
echo [4/6] hde64.c
gcc -O2 -Ivendor\minhook\include -Ivendor\minhook\src -c vendor\minhook\src\hde\hde64.c -o obj\hde64.o || goto :err

echo [5/6] executor.dll
rem --exclude-all-symbols: MinGW's default exports *every* symbol, which puts
rem every mangled name plus the image's own file name into the export table.
g++ -O2 -shared -static -static-libgcc -static-libstdc++ -s -Wl,--exclude-all-symbols ^
    -Ivendor\minhook\include -Iexecutor ^
    executor\dllmain.cpp executor\env.cpp executor\rbx.cpp executor\sigs.cpp ^
    executor\drhook.cpp ^
    obj\buffer.o obj\hook.o obj\trampoline.o obj\hde64.o ^
    -o build\executor.dll -lpsapi || goto :err

echo [6/6] zaka-injector.exe
g++ -O2 -municode -static -o build\zaka-injector.exe ^
    injector\main.cpp injector\manualmap.cpp || goto :err

echo.
echo   OK  -^>  build\executor.dll  +  build\zaka-injector.exe
goto :eof

:err
echo.
echo   BUILD FAILED
exit /b 1
