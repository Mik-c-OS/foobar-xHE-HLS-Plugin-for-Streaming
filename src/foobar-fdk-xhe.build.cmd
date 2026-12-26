@echo off
:: xHE/HLS Plugin for Streaming - build script (MSVC x64, static CRT)
:: Self-contained: works from any directory layout, no external temp directories.
::
:: Dependency locations (all optional environment variables):
::   FOO_MSVC_DIR  portable MSVC root (contains setup_x64.bat, VC\Tools\MSVC\...,
::                 Windows Kits\10\Include\...); default: <script>\deps\msvc
::   FOO_FB_SDK    foobar2000 SDK dir (contains foobar2000\SDK, pfc, sdk-license.txt);
::                 default: <script>\deps\foobar2000-sdk
::   FOO_FDK_DIR   FDK AAC dir (contains include\fdk-aac and include\fdk-xhe-aac);
::                 default: <script>\deps\fdk-aac
::   FOO_OUT_DIR   output directory for foo_xHE-HLS-streaming.dll and license texts;
::                 default: <root>\bin in the project layout, else <script>\bin
::   FOO_BUILD_DIR intermediates and logs; default: <root>\build\foobar-fdk-xhe
::                 in the project layout, else <script>\build
:: The project layout is detected when the script sits in <root>\src\foobar-fdk-xhe
:: (with <root>\src\foobar-fdk-xhe\foobar-fdk-xhe.cpp) or directly in <root>\src
:: (with a sibling <root>\bin folder and <root>\src\foobar-fdk-xhe.cpp).

setlocal EnableExtensions

for %%I in ("%~dp0.") do set "xHere=%%~fI"
for %%I in ("%~dp0..\..") do set "xRootCandidate=%%~fI"
set "xProject=0"
if exist "%xRootCandidate%\src\foobar-fdk-xhe\foobar-fdk-xhe.cpp" set "xProject=1"
if "%xProject%"=="0" if exist "%xHere%\foobar-fdk-xhe.cpp" for %%I in ("%~dp0..") do if exist "%%~fI\src\foobar-fdk-xhe.cpp" if exist "%%~fI\bin" set "xProject=2"
if "%xProject%"=="1" (set "xRoot=%xRootCandidate%") else if "%xProject%"=="2" (for %%I in ("%~dp0..") do set "xRoot=%%~fI") else (set "xRoot=%xHere%")
set "xSrc=%xHere%\foobar-fdk-xhe.cpp"
if not exist "%xSrc%" if exist "%xRoot%\src\foobar-fdk-xhe\foobar-fdk-xhe.cpp" set "xSrc=%xRoot%\src\foobar-fdk-xhe\foobar-fdk-xhe.cpp"

set "xOut=%xRoot%\bin"
set "xBuild=%xRoot%\build\foobar-fdk-xhe"
if "%xProject%"=="0" set "xOut=%xHere%\bin"
if "%xProject%"=="0" set "xBuild=%xHere%\build"
if defined FOO_OUT_DIR set "xOut=%FOO_OUT_DIR%"
if defined FOO_BUILD_DIR set "xBuild=%FOO_BUILD_DIR%"
for %%I in ("%xOut%") do set "xOut=%%~fI"
for %%I in ("%xBuild%") do set "xBuild=%%~fI"

set "xMsvcDir=%xHere%\deps\msvc"
if exist "%xRoot%\deps\msvc\setup_x64.bat" set "xMsvcDir=%xRoot%\deps\msvc"
if defined FOO_MSVC_DIR set "xMsvcDir=%FOO_MSVC_DIR%"
for %%I in ("%xMsvcDir%") do set "xMsvcDir=%%~fI"

set "xFbSdk=%xHere%\deps\foobar2000-sdk"
if exist "%xRoot%\deps\foobar2000-sdk\foobar2000\SDK\foobar2000.h" set "xFbSdk=%xRoot%\deps\foobar2000-sdk"
if defined FOO_FB_SDK set "xFbSdk=%FOO_FB_SDK%"
for %%I in ("%xFbSdk%") do set "xFbSdk=%%~fI"

set "xFdk=%xHere%\deps\fdk-aac"
if exist "%xRoot%\deps\fdk-aac\include\fdk-aac\aacdecoder_lib.h" set "xFdk=%xRoot%\deps\fdk-aac"
if defined FOO_FDK_DIR set "xFdk=%FOO_FDK_DIR%"
for %%I in ("%xFdk%") do set "xFdk=%%~fI"

set "xWork=%xBuild%\work"
set "xLogs=%xBuild%\logs"
set "xHelp=usage: foobar-fdk-xhe.build.cmd [-c / --clean] [-h / --help]"
set "xHelp2=env:   FOO_MSVC_DIR FOO_FB_SDK FOO_FDK_DIR [FOO_OUT_DIR] [FOO_BUILD_DIR]"
set "xClean="
set "xMissing="

:argloop
if "%~1"=="" goto :args_done
if /I "%~1"=="-c" set "xClean=1"
if /I "%~1"=="--clean" set "xClean=1"
if /I "%~1"=="-h" goto :help
if /I "%~1"=="--help" goto :help
set "xBad=%~1"
goto :badarg

:badarg
echo([ERR][unknown option: %xBad%]
echo(%xHelp%
echo(%xHelp2%
endlocal
exit /b 2

:help
echo(%xHelp%
echo(%xHelp2%
echo(
echo(  Dependency directories default to ^<script dir^>\deps\msvc,
echo(  ^<script dir^>\deps\foobar2000-sdk and ^<script dir^>\deps\fdk-aac.
echo(  Portable MSVC 14.44.35207 + Windows SDK 10.0.26100.0:
echo(    https://gist.github.com/mmozeiko/7f3162ec2988e81e56d5c4e22cde9977
echo(  foobar2000 SDK 2026-12-03:
echo(    https://www.foobar2000.org/downloads/SDK-2026-12-03.7z
echo(  FDK AAC 3.0.0-1 (extract ucrt64\ from the MSYS2 package):
echo(    https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-fdk-aac-3.0.0-1-any.pkg.tar.zst
echo(  Output: %xOut%\foo_xHE-HLS-streaming.dll
echo(  Build:  %xBuild%
endlocal
exit /b 0

:args_done
:: ---------------------------------------------------------------------------
:: Prerequisites: check all, report everything missing in one pass.
set "xMiss=0"

call :need "foobar-fdk-xhe source" "%xSrc%" "place foobar-fdk-xhe.cpp next to this script" "" ""

call :find_msvc

set "xFbSdkUrl=https://www.foobar2000.org/downloads/SDK-2026-12-03.7z"
call :need "foobar2000 SDK (foobar2000.h)" "%xFbSdk%\foobar2000\SDK\foobar2000.h" "set FOO_FB_SDK to the extracted SDK-2026-12-03 dir" "%xFbSdkUrl%" ""
call :need "foobar2000 SDK pfc sources" "%xFbSdk%\pfc\audio_math.cpp" "set FOO_FB_SDK to the extracted SDK-2026-12-03 dir" "%xFbSdkUrl%" ""
call :need "foobar2000 SDK component_client" "%xFbSdk%\foobar2000\foobar2000_component_client\component_client.cpp" "set FOO_FB_SDK to the extracted SDK-2026-12-03 dir" "%xFbSdkUrl%" ""
call :need "foobar2000 SDK shared-x64.lib" "%xFbSdk%\foobar2000\shared\shared-x64.lib" "set FOO_FB_SDK to the extracted SDK-2026-12-03 dir" "%xFbSdkUrl%" ""
call :need "foobar2000 SDK license" "%xFbSdk%\sdk-license.txt" "set FOO_FB_SDK to the extracted SDK-2026-12-03 dir" "%xFbSdkUrl%" ""
call :need "pfc license" "%xFbSdk%\pfc\pfc-license.txt" "set FOO_FB_SDK to the extracted SDK-2026-12-03 dir" "%xFbSdkUrl%" ""

set "xFdkUrl=https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-fdk-aac-3.0.0-1-any.pkg.tar.zst"
call :need "FDK AAC decoder header" "%xFdk%\include\fdk-aac\aacdecoder_lib.h" "set FOO_FDK_DIR to the extracted ucrt64 dir" "%xFdkUrl%" ""
call :need "FDK AAC xHE encoder header" "%xFdk%\include\fdk-xhe-aac\xHEAACEnc.h" "set FOO_FDK_DIR to the extracted ucrt64 dir" "%xFdkUrl%" ""

if not "%xMiss%"=="0" goto :missing

if not exist "%xLogs%" mkdir "%xLogs%"
if not exist "%xOut%" mkdir "%xOut%"
if not exist "%xWork%\plugin" mkdir "%xWork%\plugin"
if exist "%xOut%\foo_xHE-HLS-streaming.exp" del /Q "%xOut%\foo_xHE-HLS-streaming.exp"
if exist "%xOut%\foo_xHE-HLS-streaming.lib" del /Q "%xOut%\foo_xHE-HLS-streaming.lib"

if defined xClean (
    if exist "%xWork%\pfc" rmdir /S /Q "%xWork%\pfc"
    if exist "%xWork%\sdk" rmdir /S /Q "%xWork%\sdk"
    if exist "%xWork%\plugin\foobar-fdk-xhe.obj" del /Q "%xWork%\plugin\foobar-fdk-xhe.obj"
)

call "%xMsvcDir%\setup_x64.bat" >NUL

:: ---------------------------------------------------------------------------
:: SDK component libraries (one-time, on demand or clean)
if exist "%xWork%\pfc\pfc.lib" goto :pfc_ready
set "xFail=static pfc.lib (see %xLogs%\build-pfc.log)"
if exist "%xWork%\pfc" rmdir /S /Q "%xWork%\pfc"
mkdir "%xWork%\pfc"
pushd "%xWork%\pfc"
> sources.rsp (
    for %%F in ("%xFbSdk%\pfc\*.cpp") do if /I not "%%~nxF"=="selftest.cpp" echo("%%~fF"
)
cl.exe /nologo /c /MP /std:c++20 /EHsc /O1 /DNDEBUG /D_UNICODE /DUNICODE /D_CRT_SECURE_NO_WARNINGS /I "%xFbSdk%\pfc" /I "%xFbSdk%" @sources.rsp > "%xLogs%\build-pfc.log" 2>&1
if errorlevel 1 goto :build_fail_pop
> objs.rsp (
    for %%F in ("*.obj") do echo("%%~fF"
)
lib.exe /nologo /OUT:"%xWork%\pfc\pfc.lib" @objs.rsp > "%xLogs%\build-pfc-lib.log" 2>&1
if errorlevel 1 goto :build_fail_pop
popd
:pfc_ready

if exist "%xWork%\sdk\sdk.lib" goto :sdk_ready
set "xFail=static sdk.lib (see %xLogs%\build-sdk.log)"
if exist "%xWork%\sdk" rmdir /S /Q "%xWork%\sdk"
mkdir "%xWork%\sdk"
pushd "%xWork%\sdk"
> sources.rsp (
    for %%F in ("%xFbSdk%\foobar2000\SDK\*.cpp") do echo("%%~fF"
    echo("%xFbSdk%\foobar2000\foobar2000_component_client\component_client.cpp"
)
cl.exe /nologo /c /MP /std:c++20 /EHsc /O1 /DNDEBUG /D_UNICODE /DUNICODE /D_CRT_SECURE_NO_WARNINGS /I "%xFbSdk%\foobar2000" /I "%xFbSdk%" /I "%xFbSdk%\foobar2000\SDK" @sources.rsp > "%xLogs%\build-sdk.log" 2>&1
if errorlevel 1 goto :build_fail_pop
> objs.rsp (
    for %%F in ("*.obj") do echo("%%~fF"
)
lib.exe /nologo /OUT:"%xWork%\sdk\sdk.lib" @objs.rsp > "%xLogs%\build-sdk-lib.log" 2>&1
if errorlevel 1 goto :build_fail_pop
popd
:sdk_ready

:: ---------------------------------------------------------------------------
:: Compile and link the plugin
set "xFail=plugin compile (see %xLogs%\build-plugin.log)"
cl.exe /nologo /c /std:c++20 /EHsc /O1 /MT /DNDEBUG /D_UNICODE /DUNICODE /D_CRT_SECURE_NO_WARNINGS ^
    /I "%xFbSdk%\foobar2000" ^
    /I "%xFbSdk%" ^
    /I "%xFdk%\include" ^
    /Fo"%xWork%\plugin\foobar-fdk-xhe.obj" "%xSrc%" > "%xLogs%\build-plugin.log" 2>&1
if errorlevel 1 goto :build_fail

set "xFail=plugin link (see %xLogs%\build-link.log)"
link.exe /nologo /DLL /OUT:"%xOut%\foo_xHE-HLS-streaming.dll" /IMPLIB:"%xWork%\plugin\foo_xHE-HLS-streaming.lib" /PDB:NONE ^
    "%xWork%\plugin\foobar-fdk-xhe.obj" ^
    "%xWork%\pfc\pfc.lib" ^
    "%xWork%\sdk\sdk.lib" ^
    "%xFbSdk%\foobar2000\shared\shared-x64.lib" ^
    kernel32.lib user32.lib shell32.lib ole32.lib advapi32.lib > "%xLogs%\build-link.log" 2>&1
if errorlevel 1 goto :build_fail

:: ---------------------------------------------------------------------------
:: License texts of the statically linked SDK parts to the output dir (flat, unchanged).
:: The FDK runtime DLLs and licenses are not delivery content (license decision A).
set "xFail=copy licenses (see %xLogs%)"
copy /Y "%xFbSdk%\pfc\pfc-license.txt" "%xOut%\pfc.pfc-license.txt" >NUL
if errorlevel 1 goto :build_fail
copy /Y "%xFbSdk%\sdk-license.txt" "%xOut%\foobar2000-sdk.sdk-license.txt" >NUL
if errorlevel 1 goto :build_fail

echo([OK][build: %xOut%\foo_xHE-HLS-streaming.dll]
endlocal
exit /b 0

:missing
echo([ERR][build aborted: %xMiss% missing]
echo([HINT][set FOO_MSVC_DIR / FOO_FB_SDK / FOO_FDK_DIR or place deps under ^<script dir^>\deps]
endlocal
exit /b 1

:build_fail_pop
popd
:build_fail
echo([ERR][build failed: %xFail%]
endlocal
exit /b 1

:: ---------------------------------------------------------------------------
:: :find_msvc - locates setup_x64.bat, cl.exe/link.exe/lib.exe and a Windows SDK
:find_msvc
set "xMsvcUrl=https://gist.github.com/mmozeiko/7f3162ec2988e81e56d5c4e22cde9977"
set "xCl="
set "xSdkVer="
call :need "portable MSVC setup (setup_x64.bat)" "%xMsvcDir%\setup_x64.bat" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
if exist "%xMsvcDir%\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe" set "xCl=%xMsvcDir%\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe"
if not defined xCl for /d %%D in ("%xMsvcDir%\VC\Tools\MSVC\*") do if not defined xCl if exist "%%~fD\bin\Hostx64\x64\cl.exe" set "xCl=%%~fD\bin\Hostx64\x64\cl.exe"
if defined xCl call :need "MSVC cl.exe" "%xCl%" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
if not defined xCl call :need "MSVC cl.exe" "%xMsvcDir%\VC\Tools\MSVC\VERSION\bin\Hostx64\x64\cl.exe" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
set "xVcBin="
if defined xCl for %%I in ("%xCl%") do set "xVcBin=%%~dpI"
if defined xVcBin call :need "MSVC link.exe" "%xVcBin%link.exe" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
if defined xVcBin call :need "MSVC lib.exe" "%xVcBin%lib.exe" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
if exist "%xMsvcDir%\Windows Kits\10\Include\10.0.26100.0\um\Windows.h" set "xSdkVer=10.0.26100.0"
if not defined xSdkVer for /d %%D in ("%xMsvcDir%\Windows Kits\10\Include\*") do if not defined xSdkVer if exist "%%~fD\um\Windows.h" set "xSdkVer=%%~nxD"
if defined xSdkVer (set "xSdkHdr=%xMsvcDir%\Windows Kits\10\Include\%xSdkVer%\um\Windows.h") else (set "xSdkHdr=")
if defined xSdkHdr call :need "Windows SDK (um\Windows.h)" "%xSdkHdr%" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
if not defined xSdkHdr call :need "Windows SDK (um\Windows.h)" "%xMsvcDir%\Windows Kits\10\Include\VERSION\um\Windows.h" "set FOO_MSVC_DIR to the portable MSVC root" "%xMsvcUrl%" ""
exit /b 0

:need
if "%~2"=="" goto :need_missing
if exist "%~2" exit /b 0
:need_missing
set /a xMiss+=1
set "xLine=[MISS][%~1][expected %~2][%~3]"
if not "%~4"=="" set "xLine=%xLine%[%~4]"
if not "%~5"=="" set "xLine=%xLine%[found %~5]"
echo(%xLine%
exit /b 0

::end
