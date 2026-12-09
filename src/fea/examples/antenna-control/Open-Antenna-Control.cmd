@echo off
start "" /D "%~dp0." "%~dp0..\..\bin\fea.exe" --control "antenna-ringdown.rcontrol"
