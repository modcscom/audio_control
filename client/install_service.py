"""
Windows服务安装脚本
使用 nssm (Non-Sucking Service Manager) 或 pywin32 安装为系统服务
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
    service_name = "AudioControlStudent"
    exe_path = sys.executable
    script_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "student_service.py")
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
        subprocess.run([nssm_path, "stop", service_name], capture_output=True)
        subprocess.run([nssm_path, "remove", service_name, "confirm"], capture_output=True)
        
        # 安装新服务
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
            "声卡远程控制系统 - 学生端服务"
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
        
        # 尝试启动服务（可能失败，但不影响安装）
        try:
            import time
            subprocess.run([nssm_path, "start", service_name], check=True, timeout=10)
            print(f"\n服务 '{service_name}' 安装成功并已启动！")
        except subprocess.TimeoutExpired:
            print(f"\n服务 '{service_name}' 安装成功！")
            print("服务启动超时，请稍后手动启动或重启计算机")
        except subprocess.CalledProcessError as e:
            print(f"\n服务 '{service_name}' 安装成功！")
            print(f"服务启动失败（可能正在启动中），请稍后手动启动")
        
        print(f"服务已设置为自动启动")
        return True
        
    except subprocess.CalledProcessError as e:
        print(f"安装服务失败: {e}")
        return False


def uninstall_service():
    """卸载服务"""
    service_name = "AudioControlStudent"
    
    # 尝试使用 nssm
    nssm_paths = [
        "nssm.exe",
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "nssm.exe"),
        r"C:\Windows\System32\nssm.exe",
        r"C:\Windows\nssm.exe",
    ]
    
    for nssm_path in nssm_paths:
        if os.path.exists(nssm_path):
            try:
                subprocess.run([nssm_path, "stop", service_name], capture_output=True)
                subprocess.run([nssm_path, "remove", service_name, "confirm"], check=True)
                print(f"服务 '{service_name}' 已卸载")
                return True
            except:
                pass
    
    # 尝试使用 sc
    try:
        subprocess.run(["sc", "stop", service_name], capture_output=True)
        subprocess.run(["sc", "delete", service_name], check=True)
        print(f"服务 '{service_name}' 已卸载")
        return True
    except:
        pass
    
    print(f"未找到服务 '{service_name}'")
    return False


def main():
    """主函数"""
    if not is_admin():
        print("请以管理员权限运行此脚本！")
        print("右键点击脚本，选择'以管理员身份运行'")
        input("按回车键退出...")
        return
    
    print("=" * 50)
    print("声卡远程控制系统 - 学生端服务安装")
    print("=" * 50)
    print()
    print("1. 安装服务")
    print("2. 卸载服务")
    print("3. 退出")
    print()
    
    choice = input("请选择操作 (1-3): ").strip()
    
    if choice == "1":
        print("\n正在安装服务...")
        if install_with_nssm():
            print("\n安装完成！")
            print("服务将在系统启动时自动运行")
            print("日志文件位置: logs/service_stdout.log")
        else:
            print("\n安装失败！")
    
    elif choice == "2":
        print("\n正在卸载服务...")
        if uninstall_service():
            print("\n卸载完成！")
        else:
            print("\n卸载失败！")
    
    else:
        print("退出")
    
    input("\n按回车键退出...")


if __name__ == "__main__":
    main()
