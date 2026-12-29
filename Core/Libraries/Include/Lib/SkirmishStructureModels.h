#pragma once

#include <cstddef>
#include <string_view>

namespace rts {

// The plan can contain power plants. Construction commands supplement only
// supply centers, including those identified by their resource dock behavior.
struct SkirmishStructureCandidate
{
	enum class Source { BuildList, BuilderCommand };
	bool structure = false;
	bool buildable = false;
	bool hasVariations = false;
	bool supplyCenter = false;
	bool supplyDock = false;
	bool power = false;
	bool cashGenerator = false;

	bool eligible(Source source) const
	{
		if (!structure || !buildable || hasVariations) return false;
		if (source == Source::BuilderCommand) return supplyCenter || supplyDock;
		return supplyCenter || (power && !cashGenerator);
	}
};

// A map-load plan borrows immutable module strings until submission. Keep
// first-use order and bound the work even for unusually large modded lists.
class SkirmishStructureModels
{
public:
	static constexpr std::size_t Capacity = 128;

	bool add(const char *name, bool normal, bool current)
	{
		if ((!normal && !current) || !name || m_count == Capacity) return false;
		const std::string_view model(name);
		// Only bare model stems use the same lookup as preloadModelAssets.
		// Qualified mesh names and custom paths remain on demand.
		if (model.empty() || model.size() > 255 || model.find_first_of("./\\:") != model.npos ||
			equal(model, "NONE")) return false;
		for (std::size_t i = 0; i < m_count; ++i)
			if (equal(model, m_models[i])) return false;
		m_models[m_count++] = name;
		return true;
	}

	std::size_t size() const { return m_count; }
	const char *operator[](std::size_t i) const { return m_models[i]; }

private:
	static char fold(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
	static bool equal(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size()) return false;
		for (std::size_t i = 0; i < a.size(); ++i)
			if (fold(a[i]) != fold(b[i])) return false;
		return true;
	}
	const char *m_models[Capacity];
	std::size_t m_count = 0;
};

} // namespace rts
