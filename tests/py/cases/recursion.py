def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)
for i in range(10):
    print(fib(i))
def countdown(n):
    if n == 0:
        return "done"
    return countdown(n - 1)
print(countdown(15))
