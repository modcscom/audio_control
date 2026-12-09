' 隐藏DOS窗口启动教师端服务器
Set WshShell = CreateObject("WScript.Shell")
WshShell.CurrentDirectory = Left(WScript.ScriptFullName, InStrRev(WScript.ScriptFullName, "\") - 1)
' 使用python运行（不是pythonw），因为GUI程序需要python
WshShell.Run "python teacher_server.py", 0, False
Set WshShell = Nothing
