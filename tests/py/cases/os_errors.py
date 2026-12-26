import os
try:
    os.listdir('/nope')
except FileNotFoundError as e:
    print("FNF:", e)
try:
    os.listdir('/hello.txt')
except NotADirectoryError as e:
    print("NAD:", e)
for bad in ['missing', '/etc/motd', '']:
    try:
        os.listdir(bad)
    except OSError as e:
        print("OSError:", e)
try:
    os.listdir('/nope')
except Exception as e:
    print("Exception:", e)
try:
    os.listdir(3)
except TypeError as e:
    print(e)
try:
    os.listdir('/', '/')
except TypeError as e:
    print(e)
try:
    os.path.exists()
except TypeError as e:
    print(e)
try:
    os.path.exists(None)
except TypeError as e:
    print(e)
try:
    os.getcwd(1)
except TypeError as e:
    print(e)
try:
    os.chdir
except AttributeError as e:
    print(e)
try:
    os.path.join
except AttributeError as e:
    print(e)
try:
    import os.nope
except ModuleNotFoundError as e:
    print(e)
try:
    raise FileNotFoundError("mine")
except OSError as e:
    print(e)
try:
    raise OSError("plain")
except FileNotFoundError:
    print("wrong")
except OSError as e:
    print(e)
long = '/'
while len(long) < 300:
    long = long + 'abcdefghi/'
print(len(long), os.path.exists(long))
try:
    os.listdir(long)
except FileNotFoundError:
    print("too long")
os.listdir('/gone')
