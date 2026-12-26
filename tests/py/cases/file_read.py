f = open('/hello.txt')
print(f)
print(f.closed)
print(f.read() == "hello\nworld\n")
print(f.read() == "", f.readline() == "", f.readlines())
f.close()
print(f.closed, f)
f.close()

f = open('/home/notes.txt', 'r')
print(f.read(2), f.read(0) == "", f.read(3) == "e\nt")
print(f.readline() == "wo\n")
print(f.read(None) == "three\n", f.read(-1) == "")
f.close()

f = open('/home/notes.txt', 'rt')
first = f.readline()
print(first == "one\n", first[:-1])
print(f.readlines())
f.close()

# iteration reads a line at a time; the last line needs no newline
count = 0
motd = open('/etc/motd')
for line in motd:
    count = count + 1
    print(count, line)
motd.close()
f = open('/home/notes.txt')
for line in f:
    print(line, end="")
    if line == "two\n":
        break
print(f.readline(), end="")
for line in f:
    print("not reached")
f.close()

# an empty file
f = open('/home/a.py')
print(f.read() == "", f.readlines())
for line in f:
    print("not reached")
f.close()

# mode by keyword, and several files open at once
a = open('/hello.txt', mode='r')
b = open(mode='r', *['/hello.txt'])
print(a.readline() == b.readline(), a.read(1), b.read(2))
a.close()
print(a.closed, b.closed, b.read(3))
b.close()

# a slot is reused after close(); the old handle stays closed
old = open('/hello.txt')
old.close()
new = open('/etc/motd')
print(old.closed, new.closed, new.read())
try:
    old.read()
except ValueError as e:
    print("ValueError:", e)
new.close()

def first_line(path):
    f = open(path)
    line = f.readline()
    f.close()
    return line[:-1]
print([first_line('/hello.txt'), first_line('/home/notes.txt')])

# open(...).method() and `for ... in open(...)` close the file themselves,
# so one-liners do not run into the limit of 8 open files
total = 0
for i in range(30):
    total = total + len(open('/hello.txt').read()) + len(open('/hello.txt').readlines())
    for line in open('/home/notes.txt'):
        total = total + 1
        if line == "two\n":
            break
def has_line(path, wanted):
    for line in open(path):
        if line == wanted:
            return True
    return False
for i in range(10):
    total = total + len([has_line('/home/notes.txt', "one\n")])
print(total, has_line('/hello.txt', "world\n"), has_line('/hello.txt', "nope\n"))
held = []
for i in range(8):
    held.append(open('/hello.txt'))
print(len(held), held[7].readline(), end="")
for f in held:
    f.close()

# a variable named open is not the builtin
def fake(path):
    return path + "!"
open = fake
print(open('/hello.txt'))
