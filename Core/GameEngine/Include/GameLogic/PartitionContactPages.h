#pragma once

#include <new>

// Per-update storage only. Contact addresses must survive later insertions
// and removals until both collision callbacks have run. Pages never move.
// Node is the actual title contact type, including its pool glue.
template<class Node>
struct PartitionContactPage
{
	enum { Capacity = 256 };
	PartitionContactPage *previous;
	Node nodes[Capacity];

	static PartitionContactPage *create() { return new (std::nothrow) PartitionContactPage; }
};

template<class Node>
class PartitionContactPages
{
public:
	typedef PartitionContactPage<Node> Page;
	typedef Page *(*CreatePage)();

	explicit PartitionContactPages(CreatePage create) : m_create(create) {}
	~PartitionContactPages() { reset(); }
	PartitionContactPages(const PartitionContactPages &) = delete;
	PartitionContactPages &operator=(const PartitionContactPages &) = delete;

	Node *append()
	{
		if (m_used == Page::Capacity)
		{
			if (m_spilled)
				return nullptr;
			Page *page = m_create ? m_create() : nullptr;
			if (!page)
			{
				// Never interleave paged and pooled nodes. All later
				// prepends use the legacy pool until this pass ends.
				m_spilled = true;
				return nullptr;
			}
			page->previous = m_page;
			m_page = page;
			m_used = 0;
		}
		return &m_page->nodes[m_used++];
	}

	// Contacts are prepended, never unlinked (removal nulls the pair).
	// The list prefix before this address consists only of pooled nodes.
	Node *last() const { return m_page ? &m_page->nodes[m_used - 1] : nullptr; }

	void reset()
	{
		while (m_page)
		{
			Page *page = m_page;
			m_page = page->previous;
			delete page;
		}
		m_used = Page::Capacity;
		m_spilled = false;
	}

private:
	CreatePage m_create;
	Page *m_page = nullptr;
	int m_used = Page::Capacity;
	bool m_spilled = false;
};
