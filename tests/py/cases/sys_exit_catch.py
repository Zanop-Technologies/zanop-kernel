import sys
try:
    sys.exit(5)
except SystemExit as e:
    print("caught", e)
try:
    sys.exit("text")
except SystemExit as e:
    print("caught", e)
try:
    sys.exit()
except:
    print("bare except catches it")
try:
    sys.exit(1, 2)
except TypeError as e:
    print(e)
try:
    try:
        sys.exit(9)
    except SystemExit:
        try:
            sys.exit(2)
        except SystemExit:
            pass
        raise
finally:
    print("leaving")
