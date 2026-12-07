#!/usr/bin/make -f
#
# Raft Factory build.
#   make          builds ./server ./client ./ctl
#   make debug    same, with -g -O0
#   make clean
#
# C++17, standard library + POSIX sockets only.

CXX      ?= g++
CXXFLAGS ?= -O2
CXXFLAGS += -Wall -std=c++17 -pthread -MMD -MP
LDFLAGS  += -pthread

COMMON_SRCS := Messages.cpp Net.cpp Common.cpp
SERVER_SRCS := ServerMain.cpp ServerThread.cpp ServerRaft.cpp ServerStorage.cpp \
               ServerFactory.cpp ServerMetrics.cpp
CLIENT_SRCS := ClientMain.cpp ClientThread.cpp ClientStub.cpp ClientTimer.cpp
CTL_SRCS    := CtlMain.cpp

COMMON_OBJS := $(COMMON_SRCS:.cpp=.o)
SERVER_OBJS := $(SERVER_SRCS:.cpp=.o)
CLIENT_OBJS := $(CLIENT_SRCS:.cpp=.o)
CTL_OBJS    := $(CTL_SRCS:.cpp=.o)

TARGETS := server client ctl

all: $(TARGETS)

debug: CXXFLAGS := -g -O0 -Wall -std=c++17 -pthread -MMD -MP -DDEBUG
debug: $(TARGETS)

server: $(SERVER_OBJS) $(COMMON_OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^

client: $(CLIENT_OBJS) $(COMMON_OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^

ctl: $(CTL_OBJS) $(COMMON_OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f *.o *.d $(TARGETS)

-include $(wildcard *.d)

.PHONY: all debug clean
