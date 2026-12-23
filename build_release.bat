@echo off
rem ============================================================
rem 2088 一键编译发布：双击运行即可
rem 产出 release\<日期-版本>\ 发布包（Bootloader / 应用 /
rem 合并镜像 / J-Link 产线烧录脚本 / MANIFEST）
rem ============================================================
cd /d "%~dp0"

where python >nul 2>nul
if errorlevel 1 (
    echo [错误] 没有找到 python，请先安装 Python 3 并加入 PATH。
    pause
    exit /b 1
)

python -u tools\build_release.py %*

echo.
pause
