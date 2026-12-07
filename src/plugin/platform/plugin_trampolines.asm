OPTION CASEMAP:NONE

EXTERN PluginHost_DispatchCmdTramp:PROC
EXTERN PluginHost_DispatchEffFactory:PROC
EXTERN PluginHost_DispatchTrgFactory:PROC

DEF_CMD_TRAMP MACRO n
CmdTramp_&n LABEL PROC
    mov r8d, n
    jmp PluginHost_DispatchCmdTramp
ENDM

DEF_EFF_TRAMP MACRO n
EffFacTramp_&n LABEL PROC
    mov ecx, n
    jmp PluginHost_DispatchEffFactory
ENDM

DEF_TRG_TRAMP MACRO n
TrgFacTramp_&n LABEL PROC
    mov ecx, n
    jmp PluginHost_DispatchTrgFactory
ENDM

REF_CMD_TRAMP MACRO n
    QWORD CmdTramp_&n
ENDM

REF_EFF_TRAMP MACRO n
    QWORD EffFacTramp_&n
ENDM

REF_TRG_TRAMP MACRO n
    QWORD TrgFacTramp_&n
ENDM

.CODE
ALIGN 16

idx = 0
REPEAT 4096
    DEF_CMD_TRAMP %idx
    idx = idx + 1
ENDM

ALIGN 16
idx = 0
REPEAT 4096
    DEF_EFF_TRAMP %idx
    idx = idx + 1
ENDM

ALIGN 16
idx = 0
REPEAT 4096
    DEF_TRG_TRAMP %idx
    idx = idx + 1
ENDM

.CONST
ALIGN 8

PUBLIC g_cmdTrampolineTable
g_cmdTrampolineTable LABEL QWORD
idx = 0
REPEAT 4096
    REF_CMD_TRAMP %idx
    idx = idx + 1
ENDM

PUBLIC g_effFacTrampolineTable
g_effFacTrampolineTable LABEL QWORD
idx = 0
REPEAT 4096
    REF_EFF_TRAMP %idx
    idx = idx + 1
ENDM

PUBLIC g_trgFacTrampolineTable
g_trgFacTrampolineTable LABEL QWORD
idx = 0
REPEAT 4096
    REF_TRG_TRAMP %idx
    idx = idx + 1
ENDM

END
