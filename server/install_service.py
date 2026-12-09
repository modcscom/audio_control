"""
Windows服务安装脚本 - 教师端
使用 nssm (Non-Sucking Service Manager) 安装为系统服务，开机自动启动
"""
import os
import sys
import subprocess
import ctypes


def is_admin():
    """检查是否以管理员权限运行"""
    try:
        return ctypes.windll.shell32.IsUserAnAdmin()
    except:
        return False


def install_with_nssm():
    """使用 nssm 安装服务"""
    service_name = "AudioControlTeacher"
    exe_path = sys.executable
    # 使用无GUI的服务版本
    script_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "teacher_service.py")
    work_dir = os.path.dirname(os.path.abspath(__file__))
    
    # 检查 nssm 是否存在
    nssm_paths = [
        "nssm.exe",
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "nssm.exe"),
        r"C:\Windows\System32\nssm.exe",
        r"C:\Windows\nssm.exe",
    ]
    
    nssm_path = None
    for path in nssm_paths:
        if os.path.exists(path):
            nssm_path = path
            break
    
    if not nssm_path:
        print("错误: 未找到 nssm.exe")
        print("请下载 nssm 并将其放在以下位置之一:")
        print("  - 当前目录")
        print("  - C:\\Windows\\System32\\")
        print("  - C:\\Windows\\")
        print("")
        print("下载地址: https://nssm.cc/download")
        return False
    
    print(f"使用 nssm: {nssm_path}")
    
    # 安装服务
    try:
        # 停止并删除已存在的服务
        print("停止已存在的服务...")
        subprocess.run([nssm_path, "stop", service_name], capture_output=True)
        subprocess.run([nssm_path, "remove", service_name, "confirm"], capture_output=True)
        
        print("安装服务...")
        # 安装新服务 - 使用teacher_service.py（无GUI版本）
        subprocess.run([
            nssm_path, "install", service_name, exe_path,
            f'"{script_path}"'
        ], check=True)
        
        # 设置工作目录
        subprocess.run([
            nssm_path, "set", service_name, "AppDirectory", work_dir
        ], check=True)
        
        # 设置启动类型为自动
        subprocess.run([
            nssm_path, "set", service_name, "Start", "SERVICE_AUTO_START"
        ], check=True)
        
        # 设置服务描述
        subprocess.run([
            nssm_path, "set", service_name, "Description", 
            "声卡远程控制系统 - 教师端服务，用于管理学生机声卡"
        ], check=True)
        
        # 设置显示名称
        subprocess.run([
            nssm_path, "set", service_name, "DisplayName", 
            "声卡远程控制 - 教师端"
        ], check=True)
        
        # 设置日志
        log_dir = os.path.join(work_dir, "logs")
        os.makedirs(log_dir, exist_ok=True)
        
        subprocess.run([
            nssm_path, "set", service_name, "AppStdout", 
            os.path.join(log_dir, "service_stdout.log")
        ], check=True)
        
        subprocess.run([
            nssm_path, "set", service_name, "AppStderr", 
            os.path.join(log_dir, "service_stderr.log")
        ], check=True)
        
        # 设置服务启动超时时间
        subprocess.run([
            nssm_path, "set", service_name, "AppStopMethodConsole", "30000"
        ], check=True)
        
        print(f"\n服务 '{service_name}' 安装成功！")
        print("正在启动服务...")
        
        # 启动服务
        result = subprocess.run([nssm_path, "start", service_name], capture_output=True, text=True)
        if result.returncode == 0:
            print("服务启动成功！")
        else:
            print(f"服务启动失败: {result.stderr}")
            print("请手动在服务管理器中启动")
        
        print("")
        print("管理命令:")
        print(f"  启动服务: net start {service_name}")
        print(f"  停止服务: net stop {service_name}")
        print(f"  删除服务: nssm remove {service_name} confirm")
        return True
        
    except subprocess.CalledProcessError as e:
        print(f"安装服务失败: {e}")
        return False


def uninstall_service():
    """卸载服务"""
    service_name = "AudioControlTeacher"
    
    nssm_paths = [
        "nssm.exe",
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "nssm.exe"),
        r"C:\Windows\System32\nssm.exe",
        r"C:\Windows\nssm.exe",
    ]
    
    nssm_path = None
    for path in nssm_paths:
        if os.path.exists(path):
            nssm_path = path
            break
    
    if not nssm_path:
        print("错误: 未找到 nssm.exe")
        return False
    
    try:
        print("停止服务...")
        subprocess.run([nssm_path, "stop", service_name], capture_output=True)
        print("删除服务...")
        subprocess.run([nssm_path, "remove", service_name, "confirm"], check=True)
        print(f"服务 '{service_name}' 已卸载")
        return True
    except subprocess.CalledProcessError as e:
        print(f"卸载服务失败: {e}")
        return False


def main():
    """主函数"""
    print("=" * 50)
    print("声卡远程控制系统 - 教师端服务安装")
    print("=" * 50)
    print("")
    
    # 检查管理员权限
    if not is_admin():
        print("需要管理员权限！正在重新启动...")
        ctypes.windll.shell32.ShellExecuteW(None, "runas", sys.executable, " ".join(sys.argv), None, 1)
        return
    
    import argparse
    parser = argparse.ArgumentParser(description="教师端服务安装工具")
    parser.add_argument("--uninstall", action="store_true", help="卸载服务")
    args = parser.parse_args()
    
    if args.uninstall:
        uninstall_service()
    else:
        install_with_nssm()
    
    print("")
    input("按回车键退出...")


if __name__ == "__main__":
    main()
