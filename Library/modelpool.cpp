#include "modelpool.hpp"
#include "libraryloader.hpp"
#include "zexception.hpp"

#include <map>
#include <mutex>

namespace Zigurat
{

  namespace
  {
    // A model, and the object it came from. The object first: members go in
    // reverse, so it is closed only once the model, whose destructor is its
    // code, is destroyed.
    struct Held
    {
      std::shared_ptr<void> object;
      std::shared_ptr<void> model;
    };

    // Function-local rather than file-static, so the map is built the first time
    // it is asked for rather than at some point during static initialisation
    // whose order relative to a caller in another translation unit is not
    // defined. An object's static initialiser can reach this -- that is how an
    // index registers itself -- so the ordering is not hypothetical.
    std::map<std::string, Held>& models()
    {
      static std::map<std::string, Held> held;
      return held;
    }

    // The compiled object CODE lies in, open once more for as long as the
    // answer is kept; nothing where it lies in the program itself, which is
    // not going anywhere.
    std::shared_ptr<void> object_of(const void* code)
    {
#if !defined(_WIN32) && !defined(_WIN64)
      Dl_info info;
      if (dladdr(code, &info) != 0 && info.dli_fname != nullptr) {
	void* object = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
	if (object != nullptr)
	  return std::shared_ptr<void>(object, [] (void* handle) { dlclose(handle); });
	dlerror();
      }
#else
      (void)code;
#endif
      return nullptr;
    }

#if defined(__GNUC__) || defined(__clang__)
#define MODELPOOL_CALLER __builtin_return_address(0)
#else
#define MODELPOOL_CALLER nullptr
#endif

    std::mutex& access()
    {
      static std::mutex m;
      return m;
    }

    size_t& ceiling()
    {
      static size_t limit = 32;
      return limit;
    }
  }

  std::shared_ptr<void> ModelPool::held(const std::string& name,
					const std::function<std::shared_ptr<void> ()>& load)
  {
    {
      std::lock_guard<std::mutex> lock(access());
      auto iter = models().find(name);
      if (iter != models().end()) return iter->second.model;
    }

    // Asked before the pool's lock is taken, and not under it: the loader has a
    // lock of its own, which an object being opened holds while its static
    // initialisers run, and one of those may come here.
    std::shared_ptr<void> object = object_of(MODELPOOL_CALLER);

    // Held across the load as well as the lookup. Two requests arriving together
    // for a model nobody has yet must not both load it.
    std::lock_guard<std::mutex> lock(access());

    auto iter = models().find(name);
    if (iter != models().end()) return iter->second.model;

    if (!load) {
      throw ZiguratException(7810, "no loader given for model '" + name + "'");
    }

    if (models().size() >= ceiling()) {
      throw ZiguratException(7811, "the model pool is full at " + std::to_string(ceiling()) +
			     "; '" + name + "' was not loaded");
    }

    // Outside the map until it is built. A loader that throws leaves nothing
    // behind, so the next request tries again and gets the same error rather
    // than a remembered null.
    std::shared_ptr<void> model = load();
    if (!model) {
      throw ZiguratException(7812, "the loader for model '" + name + "' answered nothing");
    }

    models().insert({name, Held{object, model}});
    return model;
  }

  std::shared_ptr<void> ModelPool::peek(const std::string& name)
  {
    std::lock_guard<std::mutex> lock(access());
    auto iter = models().find(name);
    return (iter != models().end()) ? iter->second.model : std::shared_ptr<void>();
  }

  void ModelPool::keep(const std::string& name, const std::shared_ptr<void>& model)
  {
    // what it replaces goes with this, once the lock is given back: a model's
    // destructor and its object's are not the pool's to wait in
    Held one{object_of(MODELPOOL_CALLER), model};
    std::lock_guard<std::mutex> lock(access());

    // A replacement is not a new entry, so it is allowed at the ceiling.
    if (models().find(name) == models().end() && models().size() >= ceiling()) {
      throw ZiguratException(7811, "the model pool is full at " + std::to_string(ceiling()) +
			     "; '" + name + "' was not kept");
    }

    std::swap(models()[name], one);
  }

  bool ModelPool::release(const std::string& name)
  {
    Held gone;                          // destroyed once the lock is given back
    std::lock_guard<std::mutex> lock(access());
    auto iter = models().find(name);
    if (iter == models().end()) return false;
    std::swap(gone, iter->second);
    models().erase(iter);
    return true;
  }

  void ModelPool::clear()
  {
    std::map<std::string, Held> gone;   // likewise
    std::lock_guard<std::mutex> lock(access());
    gone.swap(models());
  }

  size_t ModelPool::count()
  {
    std::lock_guard<std::mutex> lock(access());
    return models().size();
  }

  size_t ModelPool::limit()
  {
    std::lock_guard<std::mutex> lock(access());
    return ceiling();
  }

  void ModelPool::limit(size_t value)
  {
    std::lock_guard<std::mutex> lock(access());

    // Lowering it below what is already held is allowed and keeps them: the
    // alternative is choosing which to throw away, which is the policy this
    // deliberately does not have. It stops anything new being loaded until
    // enough have been released.
    ceiling() = value;
  }

  std::vector<std::string> ModelPool::names()
  {
    std::lock_guard<std::mutex> lock(access());

    std::vector<std::string> all;
    all.reserve(models().size());
    for (const auto& entry : models()) all.push_back(entry.first);
    return all;
  }

}
