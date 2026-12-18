@echo off
cd /d "%~dp0"
cl /nologo /std:c++20 /EHsc /O2 /W3 /I..\..\mwcapture /I..\..\common hbr_replay.cpp /Fe:hbr_replay.exe
