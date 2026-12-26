import os
f = open('/home/out.txt', 'w')
print(f, f.closed)
print(os.path.exists('/home/out.txt'))
print(f.write("alpha\n"), f.write(""), f.write("beta"))
print(open('/home/out.txt').read() == "")
f.flush()
print(open('/home/out.txt').read() == "alpha\nbeta")
f.write("\ngamma\n")
f.close()
print(f.closed)
print(open('/home/out.txt').readlines())
print(sorted(os.listdir('/home')))

# 'w' empties an existing file at open
f = open('/home/out.txt', 'w')
print(open('/home/out.txt').read() == "")
f.write("fresh\n")
f.close()
print(open('/home/out.txt').read(), end="")

# 'a' keeps what is there and creates a missing file
f = open('/home/out.txt', 'a')
f.write("more\n")
f.close()
f = open('/home/log.txt', mode='at')
print(os.path.exists('/home/log.txt'))
f.close()
for word in ["x", "y", "z"]:
    log = open('/home/log.txt', 'a')
    log.write(word + "\n")
    log.close()
print(open('/home/out.txt').readlines(), open('/home/log.txt').readlines())

# a text longer than the first buffer, written in pieces
big = open('/big.txt', 'w')
total = 0
for i in range(100):
    total = total + big.write(f"line {i:03}\n")
big.close()
big = open('/big.txt')
lines = big.readlines()
big.close()
print(total, len(lines), lines[0], lines[99], end="")

# copy a file line by line
src = open('/home/notes.txt')
dst = open('/copy.txt', 'w')
for line in src:
    dst.write(line)
src.close()
dst.close()
print(open('/copy.txt').read() == open('/home/notes.txt').read())

# many files one after another: a closed file's slot is free again
for i in range(20):
    f = open('/home/out.txt', 'a')
    f.close()
print("done")
