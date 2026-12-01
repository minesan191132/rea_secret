@echo off
setlocal

set DIST=dist
if not exist %DIST% mkdir %DIST%

echo [deploy] copying artifacts to %DIST%\

if not exist build\executor.dll (
    echo [!] build\executor.dll not found - run build.bat first
    exit /b 1
)
if not exist build\zaka-injector.exe (
    echo [!] build\zaka-injector.exe not found - run build.bat first
    exit /b 1
)
if not exist launcher\src-tauri\target\release\launcher.exe (
    echo [!] launcher not found - run: cd launcher && npm run tauri build -- --no-bundle
    exit /b 1
)

copy /Y build\executor.dll              %DIST%\executor.dll
copy /Y build\zaka-injector.exe         %DIST%\zaka-injector.exe
copy /Y launcher\src-tauri\target\release\launcher.exe  %DIST%\launcher.exe
copy /Y docs\sigs.example.ini           %DIST%\sigs.example.ini

echo.
echo   dist\
echo     launcher.exe          <- run this as Administrator
echo     zaka-injector.exe     <- called by launcher (needs admin)
echo     executor.dll          <- select in launcher Inject tab
echo     sigs.example.ini      <- rename to sigs.ini, fill real patterns
echo.
echo   Before first run:
echo     1. Add exclusion in Windows Defender for this dist\ folder
echo     2. Place iqvw64e.sys here if using kernel mode
echo     3. Fill sigs.ini with real Roblox patterns
echo     4. Run launcher.exe as Administrator
echo.
goto :eof
