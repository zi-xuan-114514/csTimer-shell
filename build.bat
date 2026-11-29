@echo off
setlocal
cd /d "%~dp0"

set "SDK=%~dp0_sdk\pkg\build\native"
set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

if not exist "%SDK%\include\WebView2.h" (
  echo [ERROR] WebView2 SDK not found: %SDK%
  exit /b 1
)
if not exist "%VCVARS%" (
  echo [ERROR] vcvars64.bat not found: %VCVARS%
  exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 (
  echo [ERROR] failed to init MSVC environment
  exit /b 1
)

if not exist obj mkdir obj

echo Building...
rc /nologo /fo obj\app.res app\app.rc
if errorlevel 1 (
  echo [ERROR] resource compile failed
  exit /b 1
)
cl /nologo /std:c++17 /utf-8 /EHsc /O2 /W3 /MT /DUNICODE /D_UNICODE ^
  /I"%SDK%\include" ^
  app\main.cpp ^
  /Fo:obj\ /Fe:csTimerShell.exe ^
  obj\app.res /link /SUBSYSTEM:WINDOWS /MACHINE:X64 /OPT:REF /OPT:ICF ^
  user32.lib gdi32.lib ole32.lib oleaut32.lib ws2_32.lib shell32.lib advapi32.lib ^
  "%SDK%\x64\WebView2LoaderStatic.lib"

if errorlevel 1 (
  echo [ERROR] compile failed
  exit /b 1
)

del /q obj\*.obj 2>nul

rem ---- 合成运行目录：上游基线 -> 本站覆盖层 -> 壳控制页 ----
set "RUNROOT=%~dp0src\csTimer"
set "BASE=%~dp0_upstream\csTimer-src\src"
set "SITE=%~dp0site\csTimer"
if not exist "%RUNROOT%" mkdir "%RUNROOT%"
if exist "%BASE%" (
  robocopy "%BASE%" "%RUNROOT%" /MIR /NFL /NDL /NJH /NJS /R:1 /W:1 >nul
  echo [sync] upstream   -^> src\csTimer
)
if exist "%SITE%" (
  robocopy "%SITE%" "%RUNROOT%" /E /NFL /NDL /NJH /NJS /R:1 /W:1 >nul
  echo [sync] site overlay -^> src\csTimer
)

rem ---- deploy shell.html into runtime root (tabs + split view) ----
if exist "%RUNROOT%" (
  copy /y app\shell.html "%RUNROOT%\shell.html" >nul
  echo [deploy] shell.html    -^> %RUNROOT%\shell.html
  copy /y app\settings.html "%RUNROOT%\settings.html" >nul
  echo [deploy] settings.html -^> %RUNROOT%\settings.html
  copy /y app\ball.html "%RUNROOT%\ball.html" >nul
  echo [deploy] ball.html     -^> %RUNROOT%\ball.html
)

echo.
echo [OK] %~dp0csTimerShell.exe
for %%F in (csTimerShell.exe) do echo      size: %%~zF bytes
exit /b 0
