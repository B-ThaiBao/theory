SRCS = $(wildcard u*.cpp)
OBJS = $(SRCS:.cpp=.o)

all: $(OBJS)

%.o: %.cpp
	g++ -O2 -c $< -o $@

clean:
	rm -f *.o
