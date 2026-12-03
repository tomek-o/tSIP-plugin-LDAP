# tSIP LDAP plugin (plugin interface v2) - command line build
#
# Usage (MinGW, e.g. Code::Blocks 25.03 bundled GCC 14.2 32-bit):
#   mingw32-make              release build -> bin/Release/LDAP.dll
#   mingw32-make CONFIG=debug debug build   -> bin/Debug/LDAP.dll
#   mingw32-make clean
# or build.bat (sets MinGW path, runs make, checks DLL).
# Built DLL is copied to tSIP Debug_Build\phone and Release_Build\phone (copy_to_tsip.bat).

# recipes use cmd.exe syntax regardless of sh.exe being in PATH
SHELL = cmd.exe

CONFIG ?= release

CXX = g++

SOURCES = \
	main.cpp \
	Config.cpp \
	Ldap.cpp \
	Searcher.cpp \
	NameResolver.cpp \
	Directory.cpp \
	Page.cpp \
	SettingsDialog.cpp \
	jsoncpp/src/lib_json/json_reader.cpp \
	jsoncpp/src/lib_json/json_value.cpp \
	jsoncpp/src/lib_json/json_writer.cpp

# plugin interface header: single copy in tSIP source tree (sibling directory)
TSIP_PHONE_DIR = ../tSIP/tSIP/phone

CXXFLAGS = -std=c++17 -Wall -Wextra -Ijsoncpp/include -I$(TSIP_PHONE_DIR) -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0601
LDFLAGS = -shared -static -Wl,--add-stdcall-alias
LIBS = -lwldap32 -lcrypt32 -lcomctl32 -luser32 -lgdi32

ifeq ($(CONFIG),debug)
	OUTDIR = bin/Debug
	OBJDIR = obj/Debug
	CXXFLAGS += -g
else
	OUTDIR = bin/Release
	OBJDIR = obj/Release
	CXXFLAGS += -Os
	LDFLAGS += -s
endif

TARGET = $(OUTDIR)/LDAP.dll
# marks successful copy to tSIP - copy is retried if it failed (e.g. DLL locked by running tSIP)
COPY_STAMP = $(OUTDIR)/copied_to_tsip.stamp
OBJECTS = $(addprefix $(OBJDIR)/,$(SOURCES:.cpp=.o))

# create directory (cmd.exe syntax, backslashes)
mkdir_p = if not exist "$(subst /,\,$(1))" mkdir "$(subst /,\,$(1))"

.PHONY: all clean

all: $(TARGET) $(COPY_STAMP)

$(COPY_STAMP): $(TARGET)
	call copy_to_tsip.bat $(TARGET)
	@echo.> "$(subst /,\,$@)"

$(TARGET): $(OBJECTS) $(OBJDIR)/version.o
	@$(call mkdir_p,$(OUTDIR))
	$(CXX) $(LDFLAGS) -o $@ $(OBJECTS) $(OBJDIR)/version.o $(LIBS)

# version information resource (version.rc)
$(OBJDIR)/version.o: version.rc
	@$(call mkdir_p,$(OBJDIR))
	windres -O coff $< -o $@

# bundled third-party jsoncpp: do not report its (harmless) unused parameter warnings
$(OBJDIR)/jsoncpp/%.o: CXXFLAGS += -Wno-unused-parameter

$(OBJDIR)/%.o: %.cpp
	@$(call mkdir_p,$(dir $@))
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

clean:
	-@if exist obj rmdir /s /q obj
	-@if exist bin rmdir /s /q bin

-include $(OBJECTS:.o=.d)
