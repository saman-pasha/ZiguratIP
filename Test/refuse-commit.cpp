// A COMMIT THAT FAILS, WHEN THE TEST SAYS SO. Preloaded into a server by
// Test/run-cache-e2e.sh: while the file $REFUSE_COMMIT names is there, a
// commit throws where its first write would be, as one does on a full disk.
#include "zexception.hpp"
#include <cstdlib>
#include <dlfcn.h>
#include <unistd.h>

struct Memory;

void commit_transaction(Memory* memory);

void commit_transaction(Memory* memory)
{
  static void (*real)(Memory*) = (void (*)(Memory*))dlsym(RTLD_NEXT, "_Z18commit_transactionP6Memory");
  const char* file = getenv("REFUSE_COMMIT");
  if (file && access(file, F_OK) == 0) throw Zigurat::ZiguratException(1, "the test refuses this commit");
  real(memory);
}
