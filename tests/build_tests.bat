# build_tests.bat - builds the test host and the minimal test DLL.
#
# Uses the same flags as build.bat (static CRT) so the images behave like
# executor.dll under manual mapping.
@echo off
setlocal
if not exist build mkdir build

if exist "C:\msys64\ucrt64\bin\g++.exe" set "PATH=C:\msys64\ucrt64\bin;%PATH%"
where g++ >nul 2>nul || (
    echo   g++ not found - install MinGW-w64 or adjust PATH
    exit /b 1
)

echo [1/2] build\minimal.dll
g++ -O2 -shared -static -static-libgcc -static-libstdc++ ^
    tests\minimal.cpp -o build\minimal.dll || exit /b 1

echo [2/2] build\host.exe
g++ -O2 -static -static-libgcc -static-libstdc++ ^
    tests\host.cpp -o build\host.exe -lpsapi || exit /b 1

echo.
echo   OK  -^>  build\minimal.dll  +  build\host.exe
