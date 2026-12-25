; Tauri NSIS 安装器钩子（tauri.conf.json -> bundle.windows.nsis.installerHooks 引用）
; 本文件在 installer.nsi 顶部被 !include（早于所有 MUI_PAGE_* 展开），
; 因此顶层的 MUI_* 宏定义与 LangString 覆盖会在页面/界面初始化前生效。

; 页眉品牌横幅放在右上角（对应 modern_headerbmpr.exe 布局，内页标题在左侧宽 315px）
!ifndef MUI_HEADERIMAGE_RIGHT
  !define MUI_HEADERIMAGE_RIGHT
!endif

; 中文 Windows 下系统默认对话框字体会映射到点阵宋体，多行 Static 行距为零导致文字上下贴死。
; 标题字体通过 ^Font 设为微软雅黑；其余按钮/正文/输入框控件在页面 SHOW 钩子中统一替换为微软雅黑。
LangString ^Font 2052 "Microsoft YaHei UI"
LangString ^FontSize 2052 "9"
LangString ^Font 1033 "Microsoft YaHei UI"
LangString ^FontSize 1033 "9"
LangString ^Branding 2052 "2088Host 固件升级"
LangString ^Branding 1033 "2088Host 固件升级"

!ifndef MUI_CUSTOMFUNCTION_GUIINIT
  !define MUI_CUSTOMFUNCTION_GUIINIT BrandGuiInit
!endif
!ifndef MUI_UNCUSTOMFUNCTION_GUIINIT
  !define MUI_UNCUSTOMFUNCTION_GUIINIT un.BrandGuiInit
!endif

; 包装 MUI2 各页面通用的回调入口：保留原逻辑，在页面 SHOW 末尾（原 SHOW 回调之后、上屏之前）统一字体与页眉配色
!ifmacrodef MUI_PAGE_FUNCTION_CUSTOM
  !macroundef MUI_PAGE_FUNCTION_CUSTOM
!endif

!macro MUI_PAGE_FUNCTION_CUSTOM TYPE
  !ifdef MUI_PAGE_CUSTOMFUNCTION_${TYPE}
    Call "${MUI_PAGE_CUSTOMFUNCTION_${TYPE}}"
    !undef MUI_PAGE_CUSTOMFUNCTION_${TYPE}
  !endif
  !if "${TYPE}" == "SHOW"
    Call "${MUI_PAGE_UNINSTALLER_FUNCPREFIX}BrandFontShow"
  !endif
!macroend

; 用原生控件 ID 设置页眉配色：1037=页眉主标题，1038=页眉副标题
Function BrandApplyChrome
  GetDlgItem $R0 $HWNDPARENT 1037
  SetCtlColors $R0 "184078" "FFFFFF"
  GetDlgItem $R0 $HWNDPARENT 1038
  SetCtlColors $R0 "5B6B85" "FFFFFF"
FunctionEnd

Function un.BrandApplyChrome
  GetDlgItem $R0 $HWNDPARENT 1037
  SetCtlColors $R0 "184078" "FFFFFF"
  GetDlgItem $R0 $HWNDPARENT 1038
  SetCtlColors $R0 "5B6B85" "FFFFFF"
FunctionEnd

; 将单个控件字体的面名替换为微软雅黑，保留原字高与字重（避免改变窗口缩放比例和按钮尺寸）
Function BrandFixFont
  Exch $0
  Push $1
  Push $2
  Push $3
  Push $4
  System::Alloc 92
  Pop $2
  System::Call "user32::SendMessage(p r0, i 0x0031, p 0, p 0) p .s"
  Pop $1
  IntCmp $1 0 bf_skip
  System::Call "gdi32::GetObjectW(p r1, i 92, p r2) i .s"
  Pop $3
  IntCmp $3 0 bf_skip
  IntOp $3 $2 + 28
  System::Call 'kernel32::lstrcpynW(t .s, p r3, i 32)'
  Pop $4
  StrCmp $4 "Microsoft YaHei UI" bf_skip
  System::Call 'kernel32::lstrcpynW(p r3, w "Microsoft YaHei UI", i 32)'
  System::Call "gdi32::CreateFontIndirectW(p r2) p .s"
  Pop $1
  IntCmp $1 0 bf_skip
  System::Call "user32::SendMessage(p r0, i 0x0030, p r1, i 1)"
bf_skip:
  System::Free $2
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function un.BrandFixFont
  Exch $0
  Push $1
  Push $2
  Push $3
  Push $4
  System::Alloc 92
  Pop $2
  System::Call "user32::SendMessage(p r0, i 0x0031, p 0, p 0) p .s"
  Pop $1
  IntCmp $1 0 bf_skip
  System::Call "gdi32::GetObjectW(p r1, i 92, p r2) i .s"
  Pop $3
  IntCmp $3 0 bf_skip
  IntOp $3 $2 + 28
  System::Call 'kernel32::lstrcpynW(t .s, p r3, i 32)'
  Pop $4
  StrCmp $4 "Microsoft YaHei UI" bf_skip
  System::Call 'kernel32::lstrcpynW(p r3, w "Microsoft YaHei UI", i 32)'
  System::Call "gdi32::CreateFontIndirectW(p r2) p .s"
  Pop $1
  IntCmp $1 0 bf_skip
  System::Call "user32::SendMessage(p r0, i 0x0030, p r1, i 1)"
bf_skip:
  System::Free $2
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

; 非递归三层遍历（足以覆盖外层窗口 -> 内页对话框 -> 页面控件），分别用 $R0/$R1/$R2 作迭代器
Function BrandFontWalk
  Exch $R3
  Push $R0
  Push $R1
  Push $R2
  System::Call "user32::GetWindow(p $R3, i 5) p .s"
  Pop $R0
l1:
  IntCmp $R0 0 done
  Push $R0
  Call BrandFixFont
  System::Call "user32::GetWindow(p $R0, i 5) p .s"
  Pop $R1
l2:
  IntCmp $R1 0 l2done
  Push $R1
  Call BrandFixFont
  System::Call "user32::GetWindow(p $R1, i 5) p .s"
  Pop $R2
l3:
  IntCmp $R2 0 l3done
  Push $R2
  Call BrandFixFont
  System::Call "user32::GetWindow(p $R2, i 2) p .s"
  Pop $R2
  goto l3
l3done:
  System::Call "user32::GetWindow(p $R1, i 2) p .s"
  Pop $R1
  goto l2
l2done:
  System::Call "user32::GetWindow(p $R0, i 2) p .s"
  Pop $R0
  goto l1
done:
  Pop $R2
  Pop $R1
  Pop $R0
  Pop $R3
FunctionEnd

Function un.BrandFontWalk
  Exch $R3
  Push $R0
  Push $R1
  Push $R2
  System::Call "user32::GetWindow(p $R3, i 5) p .s"
  Pop $R0
l1:
  IntCmp $R0 0 done
  Push $R0
  Call un.BrandFixFont
  System::Call "user32::GetWindow(p $R0, i 5) p .s"
  Pop $R1
l2:
  IntCmp $R1 0 l2done
  Push $R1
  Call un.BrandFixFont
  System::Call "user32::GetWindow(p $R1, i 5) p .s"
  Pop $R2
l3:
  IntCmp $R2 0 l3done
  Push $R2
  Call un.BrandFixFont
  System::Call "user32::GetWindow(p $R2, i 2) p .s"
  Pop $R2
  goto l3
l3done:
  System::Call "user32::GetWindow(p $R1, i 2) p .s"
  Pop $R1
  goto l2
l2done:
  System::Call "user32::GetWindow(p $R0, i 2) p .s"
  Pop $R0
  goto l1
done:
  Pop $R2
  Pop $R1
  Pop $R0
  Pop $R3
FunctionEnd

Function BrandFontShow
  Call BrandApplyChrome
  Push $HWNDPARENT
  Call BrandFontWalk
FunctionEnd

Function un.BrandFontShow
  Call un.BrandApplyChrome
  Push $HWNDPARENT
  Call un.BrandFontWalk
FunctionEnd

Function BrandGuiInit
  Call BrandApplyChrome
  Push $HWNDPARENT
  Call BrandFontWalk
FunctionEnd

Function un.BrandGuiInit
  Call un.BrandApplyChrome
  Push $HWNDPARENT
  Call un.BrandFontWalk
FunctionEnd

!macro NSIS_HOOK_PREFINISHPAGE
  ; 完成页不再显示“创建桌面快捷方式”复选框（快捷方式已在安装阶段无条件创建）
  !undef MUI_FINISHPAGE_SHOWREADME
!macroend

!macro NSIS_HOOK_POSTINSTALL
  ; 无条件创建桌面快捷方式（update 模式与 /NS 无快捷方式模式下 shortcuts.nsh 内部会自行跳过）
  Call CreateOrUpdateDesktopShortcut
!macroend

!macro NSIS_HOOK_PREUNINSTALL
!macroend

!macro NSIS_HOOK_POSTUNINSTALL
!macroend
