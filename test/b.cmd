@call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0"
cl /nologo /std:c++20 /EHsc /O1 /MT /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 test.cpp ..\src\lyrics.cpp ..\src\util.cpp /Fe:test.exe /link winhttp.lib && test.exe
