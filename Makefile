CC=gcc
CFLAGS=-Wall -Wextra -g
LDFLAGS=
EXE=ServeurISY GroupeISY ClientISY AffichageISY
OBJS=ServeurISY.o GroupeISY.o ClientISY.o AffichageISY.o

all: $(EXE)

ServeurISY: ServeurISY.o
	$(CC) -o ServeurISY ServeurISY.o $(LDFLAGS)

ServeurISY.o: ServeurISY.c Commun.h
	$(CC) -c ServeurISY.c $(CFLAGS)

GroupeISY: GroupeISY.o
	$(CC) -o GroupeISY GroupeISY.o $(LDFLAGS)

GroupeISY.o: GroupeISY.c Commun.h
	$(CC) -c GroupeISY.c $(CFLAGS)

ClientISY: ClientISY.o
	$(CC) -o ClientISY ClientISY.o $(LDFLAGS)

ClientISY.o: ClientISY.c Commun.h
	$(CC) -c ClientISY.c $(CFLAGS)

AffichageISY: AffichageISY.o
	$(CC) -o AffichageISY AffichageISY.o $(LDFLAGS)

AffichageISY.o: AffichageISY.c Commun.h
	$(CC) -c AffichageISY.c $(CFLAGS)

clean:
	rm -f $(OBJS) $(EXE)
