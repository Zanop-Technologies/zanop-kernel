x = 5
y = x + 1
print(x, y)
x = x * 2
print(x)
name = "zanop"
print(name)
x = 1
def shadow():
    x = 2
    return x
print(shadow(), x)
def reads_global():
    return x + 100
print(reads_global())
