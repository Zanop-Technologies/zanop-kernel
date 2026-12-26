import os
print(os.getcwd())
print(os.listdir('/'))
print(sorted(os.listdir('/')))
print(os.listdir())
print(str(os.listdir('.')) == str(os.listdir('/')))
print(os.listdir('/home'), os.listdir('home/'), os.listdir('//home//./docs/..'))
print(os.listdir('/home/docs'))
print(len(os.listdir('/etc')))

print(os.path.exists('/'), os.path.exists('/etc'), os.path.exists('/etc/motd'))
print(os.path.exists('hello.txt'), os.path.exists('./etc/../hello.txt'))
print(os.path.exists('/nope'), os.path.exists('/etc/motd/x'), os.path.exists(''))
print(os.path.exists('/../..'), os.path.exists('/etc/'))
for name in sorted(os.listdir('/')):
    print(name, os.path.exists('/' + name))

print(os, os.path, os.path == os.path)
import os.path
print(os.getcwd(), os.path.exists('/home'))
import os.path as p
print(p.exists('/home/a.py'), p == os.path)
from os import path, getcwd as cwd
print(path.exists('/hello.txt'), cwd())
from os.path import exists
print(exists('/home/notes.txt'), exists('/home/missing'))

def count(d):
    return len(os.listdir(d))
print(count('/'), count('/home'))
