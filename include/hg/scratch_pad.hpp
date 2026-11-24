#pragma once

#include <cstddef>
#include <memory>
#include <memory_resource>

namespace hg {

namespace details {
class EvaluationScratch;
}

class EvaluationContext;
class RuntimeGraph;

// Provides temporary storage for one node invocation.
class ScratchPad {
  public:
    class MemoryResource final : public std::pmr::memory_resource {
      public:
        explicit MemoryResource(ScratchPad &scratch) noexcept : scratch_{&scratch} {}

      private:
        void *do_allocate(std::size_t size, std::size_t alignment) override;
        void do_deallocate(void *address, std::size_t size, std::size_t alignment) override;
        bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override;

        ScratchPad *scratch_;
    };

    ~ScratchPad();

    ScratchPad(const ScratchPad &) = delete;
    ScratchPad &operator=(const ScratchPad &) = delete;
    ScratchPad(ScratchPad &&other) noexcept;
    ScratchPad &operator=(ScratchPad &&) = delete;

    [[nodiscard]] void *allocate(std::size_t size, std::size_t alignment);

    // Reclaims an allocation only when it is the last allocation in its storage.
    void release_last(void *address, std::size_t size) noexcept;

    // Adapts this invocation's temporary storage to PMR. The resource must not outlive this pad.
    [[nodiscard]] MemoryResource memory_resource() noexcept { return MemoryResource{*this}; }

  private:
    friend EvaluationContext;
    friend RuntimeGraph;

    explicit ScratchPad(details::EvaluationScratch *evaluation_scratch) noexcept
        : evaluation_scratch_{evaluation_scratch} {}

    void ensure_frame();
    void reset() noexcept;

    details::EvaluationScratch *evaluation_scratch_;
    void *frame_{};
};

} // namespace hg
