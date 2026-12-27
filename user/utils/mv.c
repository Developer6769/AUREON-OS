/*
 * user/utils/mv.c - Move a file: copy it (cp.c), then remove the original.
 */
#define MOVE
#include "cp.c"

int main(int argc, char **argv)
{
    if (argc != 3) {
        print("usage: mv from to\n");
        return 2;
    }
    struct file_stat st;
    if (stat(argv[1], &st) == 0 && st.directory) {
        print("mv: ");
        print(argv[1]);
        print(": directories cannot be moved\n");
        return 1;
    }
    if (copy_file("mv", argv[1], argv[2]) != 0) {
        return 1;
    }
    const long r = remove(argv[1]);
    if (r < 0) {
        print_error("mv", argv[1], r);
        return 1;
    }
    return 0;
}
