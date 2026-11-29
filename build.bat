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

rem ---- 运行目录即源：只从上游补进本地缺失的文件，同名一律不覆盖 ----
set "RUNROOT=%~dp0src\csTimer"
set "BASE=%~dp0_upstream\csTimer-src\src"
if not exist "%RUNROOT%" mkdir "%RUNROOT%"
if exist "%BASE%" (
  robocopy "%BASE%" "%RUNROOT%" /E /XC /XN /XO /NFL /NDL /NJH /NJS /R:1 /W:1 >nul
  echo [sync] upstream 补齐漏缺文件 -^> src\csTimer
)

rem ---- 壳页部署：app\ui -> src\_ui，运行时通过 /_ui/ 访问（同源共享 localStorage）----
set "UIDST=%~dp0src\_ui"
if not exist "%UIDST%" mkdir "%UIDST%"
copy /y app\ui\shell.html "%UIDST%\shell.html" >nul
copy /y app\ui\settings.html "%UIDST%\settings.html" >nul
copy /y app\ui\ball.html "%UIDST%\ball.html" >nul
echo [deploy] shell UI -^> src\_ui

echo.
echo [OK] %~dp0csTimerShell.exe
for %%F in (csTimerShell.exe) do echo      size: %%~zF bytes

rem ---- 附属悬浮球（独立 exe，最后编译；它会切换 cwd，之后的步骤都用绝对路径）----
if exist "%~dp0ball\build_ball.bat" (
  echo.
  call "%~dp0ball\build_ball.bat"
)

exit /b 0
