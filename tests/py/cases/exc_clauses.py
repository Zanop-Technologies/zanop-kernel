# clause selection: first match wins, tuples, base classes, bare except, else
def run(kind):
    try:
        if kind == 1:
            raise ValueError("v")
        if kind == 2:
            raise KeyError("k")
        if kind == 3:
            raise ZeroDivisionError("z")
        if kind == 4:
            raise RuntimeError("r")
        if kind == 5:
            raise MemoryError("m")
    except ValueError:
        return "value"
    except (KeyError, IndexError) as e:
        return "lookup " + str(e)
    except ArithmeticError:
        return "arith"
    except Exception as e:
        return "exception " + str(e)
    else:
        return "else"

for k in range(6):
    print(k, run(k))

try:
    raise IndexError("i")
except LookupError:
    print("LookupError catches IndexError")

try:
    raise AttributeError("a")
except:
    print("bare except")

try:
    [].nope()
except AttributeError:
    print("attr")

# else runs only when nothing was raised, and is not covered by the handlers
try:
    try:
        pass
    except ValueError:
        print("unreachable")
    else:
        print("else runs")
        raise ValueError("from else")
except ValueError as e:
    print("outer got", e)
