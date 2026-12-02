/* Solin builds only the AArch64 relocatable-object compiler. */
#define TCC_VERSION "0.9.28rc"
#define CONFIG_TCCDIR "/include"
#define CONFIG_TCC_STATIC 1
#define CONFIG_TCC_SEMLOCK 0
#define CONFIG_TCC_BACKTRACE 0
#define CONFIG_TCC_BCHECK 0
#define CONFIG_TCC_SYSINCLUDEPATHS "/include"
#define TCC_TARGET_ARM64 1
#define CONFIG_SOLIN 1
#define ELF_OBJ_ONLY 1
