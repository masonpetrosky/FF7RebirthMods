# Offline scripts read DXC_EXE from CMakeCache. Always rediscover it with its matching DLL.
unset(DXC_EXE CACHE)
find_program(DXC_EXE dxc HINTS "${DXC_DIR}" NO_DEFAULT_PATH REQUIRED)
