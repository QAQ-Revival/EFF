@echo off
setlocal
pushd "%~dp0..\.."
set "pipe_vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%pipe_vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%i\VC\Auxiliary\Build\vcvars64.bat" >nul
if not exist bin\resource-directory-entry mkdir bin\resource-directory-entry
cl /nologo /utf-8 /O2 /MT /EHsc /std:c++17 /W4 /Fo"bin\resource-directory-entry\control_pipe_smoke.obj" tools\diagnostics\control_pipe_smoke.cpp /Fe"bin\resource-directory-entry\control_pipe_smoke.exe"
if errorlevel 1 (popd & exit /b 1)
bin\resource-directory-entry\control_pipe_smoke.exe
set "pipe_result=%errorlevel%"
popd
exit /b %pipe_result%
