@echo off
chcp 65001 >nul
setlocal
rem Usage: build.bat | build.bat test | build.bat lint | build.bat deps   (ASCII only: cmd mis-parses UTF-8 bat files)
set MODE=%1

rem find vcvars64.bat: vswhere first, then the fixed VS18 path
set VCV=
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer" 2>nul
if exist vswhere.exe for /f "usebackq delims=" %%p in (`"%CD%\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VCV=%%p\VC\Auxiliary\Build\vcvars64.bat
popd
if defined VCV if not exist "%VCV%" set VCV=
if not defined VCV if exist "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" set VCV=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat
if not defined VCV goto :novs
call "%VCV%" >nul 2>nul || exit /b 1

if not exist build mkdir build
rem timestamp via tiny C helper
if not exist build\t mkdir build\t
cl /nologo /O1 /Fo:build\t\ /Fe:build\ts.exe tools\ts.c >nul || exit /b 1
for /f %%i in ('build\ts.exe') do set VER=%%i
set /a V2=1%VER:~4,4%-10000, V3=1%VER:~9,4%-10000, V4=1%VER:~13,2%-100
set VERNUM=%VER:~0,4%,%V2%,%V3%,%V4%
set CFLAGS=/nologo /EHsc /O2 /MT /W4 /WX /sdl /guard:cf /utf-8 /std:c++17 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00
set SRCS=src\zip.cpp src\engine.cpp src\settings.cpp src\task.cpp src\headless.cpp

if /i "%MODE%"=="test" goto :test
if /i "%MODE%"=="lint" goto :lint
if /i "%MODE%"=="deps" goto :deps

del /q build\config-md_backup_x64*.exe 2>nul
rc /nologo /c65001 /dVER_NUM=%VERNUM% /dVER_STR=\"%VER%\" /fo build\app.res res\app.rc || exit /b 1
cl %CFLAGS% /DAPP_VER=L\"%VER%\" /Fo:build\ /Fe:build\config-md_backup_x64.exe src\main.cpp %SRCS% build\app.res /link /MACHINE:X64 /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" /OPT:REF /OPT:ICF /GUARD:CF || exit /b 1
echo built build\config-md_backup_x64.exe  version %VER%
exit /b 0

:test
if not exist build\t mkdir build\t
cl %CFLAGS% /Fo:build\t\ /Fe:build\engine_test.exe tests\engine_test.cpp %SRCS% /link /MACHINE:X64 /SUBSYSTEM:CONSOLE /GUARD:CF || exit /b 1
build\engine_test.exe
exit /b %errorlevel%

:lint
if not exist build\lint mkdir build\lint
cl %CFLAGS% /DAPP_VER=L\"lint\" /analyze /c /Fo:build\lint\ src\main.cpp %SRCS% tests\engine_test.cpp || exit /b 1
echo lint ok
exit /b 0

:deps
if not exist build\config-md_backup_x64.exe (echo [ERROR] build first & exit /b 1)
dumpbin /headers build\config-md_backup_x64.exe | findstr /c:"machine (x64)" || (echo [ERROR] not x64 & exit /b 1)
dumpbin /dependents build\config-md_backup_x64.exe > build\deps.txt
type build\deps.txt
findstr /i /r "vcruntime msvcp ucrtbase api-ms-win-crt" build\deps.txt >nul && (echo [ERROR] runtime dependency found & exit /b 1)
echo deps ok
exit /b 0

:novs
echo [ERROR] Visual Studio C++ x64 build tools not found.
echo Install: winget install Microsoft.VisualStudio.2022.BuildTools --override "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --passive"
exit /b 1
