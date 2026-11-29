@echo off
setlocal
cd /d "%~dp0"

set "SDK=%~dp0..\_sdk\pkg\build\native"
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

echo Building ScrambleBall...
cl /nologo /std:c++17 /utf-8 /EHsc /O2 /W3 /MT /DUNICODE /D_UNICODE ^
  /I"%SDK%\include" ^
  ball.cpp ^
  /Fo:obj\ /Fe:..\ScrambleBall.exe ^
  /link /SUBSYSTEM:WINDOWS /MACHINE:X64 /OPT:REF /OPT:ICF ^
  user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib shell32.lib advapi32.lib ^
  "%SDK%\x64\WebView2LoaderStatic.lib"

if errorlevel 1 (
  echo [ERROR] compile failed
  exit /b 1
)

del /q obj\*.obj 2>nul

echo.
echo [OK] %~dp0..\ScrambleBall.exe
for %%F in ("%~dp0..\ScrambleBall.exe") do echo      size: %%~zF bytes
exit /b 0
