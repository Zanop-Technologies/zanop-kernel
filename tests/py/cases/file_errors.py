def attempt(path, mode):
    try:
        open(path, mode)
        print("opened", path, mode)
    except FileNotFoundError as e:
        print("FileNotFoundError:", e)
    except IsADirectoryError as e:
        print("IsADirectoryError:", e)
    except NotADirectoryError as e:
        print("NotADirectoryError:", e)
    except OSError as e:
        print("OSError:", e)
    except ValueError as e:
        print("ValueError:", e)
    except TypeError as e:
        print("TypeError:", e)

attempt('/nope.txt', 'r')
attempt('nope.txt', 'r')
attempt('', 'r')
attempt('', 'w')
attempt('/home', 'r')
attempt('/', 'w')
attempt('/home/docs', 'a')
attempt('/nodir/new.txt', 'w')
attempt('/nodir/new.txt', 'a')
attempt('/hello.txt/new.txt', 'w')
attempt('/etc/new.txt', 'w')
attempt('/etc/motd', 'w')
print(open('/etc/motd').read())
for mode in ['', 'q', 'rw', 'rr', 't', 'rb', 'r+', 'x', 'wb+', 'R']:
    attempt('/hello.txt', mode)
attempt('/hello.txt', 3)
attempt(3, 'r')
attempt(None, 'r')

try:
    open('/nope.txt')
except OSError as e:
    print("as OSError:", e)
try:
    open('/home')
except OSError as e:
    print("as OSError:", e)
try:
    open()
except TypeError as e:
    print(e)
try:
    open('/hello.txt', 'r', 'x')
except TypeError as e:
    print(e)
try:
    open('/hello.txt', 'r', mode='r')
except TypeError as e:
    print(e)
try:
    open(mode='r')
except TypeError as e:
    print(e)
try:
    open('/hello.txt', encoding='utf-8')
except TypeError as e:
    print(e)

r = open('/hello.txt')
w = open('/home/w.txt', 'w')
try:
    r.write("x")
except OSError as e:
    print("OSError:", e)
try:
    r.write("x")
except ValueError as e:
    print("ValueError:", e)
for name in ["read", "readline", "readlines", "iter"]:
    try:
        if name == "read":
            w.read()
        elif name == "readline":
            w.readline()
        elif name == "readlines":
            w.readlines()
        else:
            for line in w:
                print("not reached")
    except OSError as e:
        print(name, "OSError:", e)
try:
    w.write(5)
except TypeError as e:
    print(e)
try:
    w.write()
except TypeError as e:
    print(e)
try:
    r.read("x")
except TypeError as e:
    print(e)
try:
    r.read(1, 2)
except TypeError as e:
    print(e)
try:
    r.readline(1)
except TypeError as e:
    print(e)
try:
    r.close(1)
except TypeError as e:
    print(e)
try:
    r.seek(0)
except AttributeError as e:
    print(e)
try:
    print(r.name)
except AttributeError as e:
    print(e)
try:
    r.closed = True
except AttributeError as e:
    print(e)
try:
    r()
except TypeError as e:
    print(e)
r.close()
w.close()

# everything but close() fails on a closed file
for name in ["read", "readline", "readlines", "write", "flush", "iter"]:
    try:
        if name == "read":
            r.read()
        elif name == "readline":
            r.readline()
        elif name == "readlines":
            r.readlines()
        elif name == "write":
            w.write("x")
        elif name == "flush":
            w.flush()
        else:
            for line in r:
                print("not reached")
    except ValueError as e:
        print(name, "ValueError:", e)
try:
    r.nope()
except AttributeError as e:
    print(e)

# closing inside the loop ends it with the error Python gives
f = open('/home/notes.txt')
try:
    for line in f:
        print(line, end="")
        f.close()
except ValueError as e:
    print("ValueError:", e)

# at most 8 files are open at once
held = []
try:
    for i in range(9):
        held.append(open('/hello.txt'))
except OSError as e:
    print(len(held), "OSError:", e)
held[0].close()
again = open('/hello.txt')
print(again.readline(), end="")
for f in held:
    f.close()
again.close()

# more lines than a list holds: nothing is consumed
big = open('/big.txt', 'w')
for i in range(100):
    big.write("a\nb\nc\n")
big.close()
big = open('/big.txt')
try:
    big.readlines()
except MemoryError as e:
    print("MemoryError:", e)
count = 0
for line in big:
    count = count + 1
print(count)
big.close()
