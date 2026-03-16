###############################################################################
#
# Makefile for OrinVideoSender (D435i ZMQ)
# By lyu20@gmu.edu
#
###############################################################################

CXX = g++
APP := OrinVideoSender

SRCS := main_d435_zmq.cpp
OBJS := $(SRCS:.cpp=.o)

# Include paths
CPPFLAGS := -std=c++11 \
	$(shell pkg-config --cflags gstreamer-1.0 gstreamer-app-1.0 glib-2.0 opencv4 libzmq)

# Compiler flags
CXXFLAGS := -Wall -Wextra -O2 -g

# Libraries
LDFLAGS := \
	$(shell pkg-config --libs gstreamer-1.0 gstreamer-app-1.0 glib-2.0 opencv4 libzmq) \
	-lpthread

all: $(APP)

debug: CXXFLAGS += -DDEBUG -g3 -O0
debug: $(APP)

%.o: %.cpp
	@echo "Compiling: $<"
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(APP): $(OBJS)
	@echo "Linking: $@"
	$(CXX) -o $@ $(OBJS) $(LDFLAGS)

clean:
	rm -rf $(APP) $(OBJS)

install: $(APP)
	@echo "Installing $(APP)..."
	install -D $(APP) /usr/local/bin/$(APP)

.PHONY: all debug clean install
