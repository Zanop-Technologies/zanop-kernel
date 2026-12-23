# finally runs on every way out of the try
def f(mode):
    try:
        if mode == 1:
            raise ValueError("boom")
        if mode == 2:
            return "returned"
        print("body ok")
    except ValueError as e:
        print("handled", e)
    finally:
        print("finally", mode)
    return "end"

print(f(0))
print(f(1))
print(f(2))

# try/finally without except: the exception keeps going after the cleanup
try:
    try:
        raise KeyError("x")
    finally:
        print("cleanup")
except KeyError as e:
    print("propagated", e)

# finally after an exception raised inside a handler
try:
    try:
        raise ValueError("first")
    except ValueError:
        raise TypeError("second")
    finally:
        print("cleanup 2")
except TypeError as e:
    print("got", e)

# break/continue leave through finally; a return in finally wins
for i in range(4):
    try:
        if i == 1:
            continue
        if i == 3:
            break
        print("loop", i)
    finally:
        print("fin", i)

def helper():
    return 7

def g():
    try:
        return "try"
    finally:
        helper()

def h():
    try:
        raise ValueError("swallowed")
    finally:
        return "finally wins"

print(g())
print(h())
