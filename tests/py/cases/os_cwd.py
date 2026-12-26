import os
print(os.getcwd())
print(os.listdir())
print(os.listdir('.'), os.listdir('docs'))
print(sorted(os.listdir('..')))
print(os.path.exists('notes.txt'), os.path.exists('hello.txt'), os.path.exists('../hello.txt'))
print(os.path.exists('/home/notes.txt'), os.path.exists('../etc/motd'))
