#-------------------------------------------------------------------------------
# FileMarker 单元测试
#
# 覆盖三个"改一次就要手工回归一次"的模块：
#   - tst_adsoperation : NTFS 标签流读写（顺序、去重、改名、删除、第三方流保留）
#   - tst_xmloperation : 标签库 XML 往返 + 旧格式（包装层）+ 损坏文件兜底
#   - tst_searchmatch  : 搜索匹配（组内 OR、组间 AND/OR、空条件）
#
# 用法：
#   mkdir tests\build && cd tests\build
#   qmake ..\tests.pro CONFIG+=debug
#   mingw32-make -f Makefile.Debug
#   .\debug\tst_filemarker.exe
#
# 注意：ADS 相关用例需要 NTFS（系统盘或工程盘都满足）；它们在临时目录里
# 建测试文件，跑完自动删除，不会碰用户的真实文件。
#-------------------------------------------------------------------------------

# 注意：这里必须链 network —— utility.cpp 里的 Utility::isOllamaServerUp()
# 用 QTcpSocket 探测 Ollama 服务的 11434 端口（HTTP 探测在服务忙于加载模型时
# 要等 2 秒以上，端口探测是瞬时的）。少链 network 会编译失败：
#   QTcpSocket: No such file or directory
QT += core testlib network
QT -= gui

CONFIG += console c++17
CONFIG -= app_bundle
TEMPLATE = app
TARGET = tst_filemarker

INCLUDEPATH += $$PWD/..

SOURCES += \
    main.cpp \
    tst_adsoperation.cpp \
    tst_xmloperation.cpp \
    tst_searchmatch.cpp \
    tst_utility.cpp \
    tst_tagexport.cpp \
    tst_dirprogress.cpp \
    tst_aimodelgroup.cpp \
    ../adsoperation.cpp \
    ../xmloperation.cpp \
    ../searchmatch.cpp \
    ../tagexport.cpp \
    ../utility.cpp \
    ../common.cpp \
    ../traversedirectory.cpp \
    ../dirprogresstracker.cpp \
    ../paralleldirtraverser.cpp

HEADERS += \
    tst_adsoperation.h \
    tst_xmloperation.h \
    tst_searchmatch.h \
    tst_utility.h \
    tst_tagexport.h \
    tst_dirprogress.h \
    tst_aimodelgroup.h \
    ../adsoperation.h
