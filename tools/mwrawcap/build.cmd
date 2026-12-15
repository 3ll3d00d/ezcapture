@echo off
rem Run from an "x64 Native Tools Command Prompt for VS" in this folder.
cl /nologo /std:c++17 /EHsc /O2 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /I ..\..\mwsdk\include mwrawcap.cpp /link /LIBPATH:..\..\mwsdk\lib\x64\Release LibMWCapture.lib
