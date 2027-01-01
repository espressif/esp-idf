/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "nvs_pagemanager.hpp"
#include <new>

using namespace std;

namespace nvs
{
PageManager::~PageManager()
{
    mPageList.clearAndFreeNodes();
    mSparePages.clearAndFreeNodes();
}

Page* PageManager::takePage()
{
    if (!mSparePages.empty()) {
        Page* page = &mSparePages.front();
        mSparePages.pop_front();
        return page;
    }
    return new (nothrow) Page();
}

bool PageManager::reserveSparePage()
{
    if (mSparePages.empty()) {
        Page* page = new (nothrow) Page();
        if (page == nullptr) {
            return false;
        }
        mSparePages.push_back(page);
    }
    return true;
}

void PageManager::freeExtraSparePages()
{
    while (mSparePages.size() > 1) {
        Page* page = &mSparePages.back();
        mSparePages.pop_back();
        delete page;
    }
}

uint32_t PageManager::freeRingIndex(uint32_t position) const
{
    uint32_t index = mFreeHead + position;
    return index >= mPageCount ? index - mPageCount : index;
}

uint32_t PageManager::freeSectorNumber(uint32_t ringIndex) const
{
    return mBaseSector + (mFreeSectors[ringIndex].mValue & ~FREE_SECTOR_NEEDS_ERASE);
}

void PageManager::pushFreeSector(uint32_t sectorNumber, bool needsErase)
{
    mFreeSectors[freeRingIndex(mFreeCount++)].mValue =
        static_cast<uint16_t>(sectorNumber - mBaseSector) | (needsErase ? FREE_SECTOR_NEEDS_ERASE : 0);
}

// Moves a page out of use; its sector goes to the back of the free ring and is erased when it is activated again,
// unless the page has been erased already
void PageManager::releasePage(Page* page, bool needsErase)
{
    mPageList.erase(page);
    pushFreeSector(page->getSectorNumber(), needsErase);
    if (mSparePages.empty()) {
        mSparePages.push_back(page);
    } else {
        delete page;
    }
}

// A FULL page whose items have all been erased holds no data, so it needs no Page object. Its sector joins the free
// ring without being erased and is erased when it is reused, after the blank sectors ahead of it. The newest page
// stays, so the list is never empty.
void PageManager::releaseErasedPages()
{
    for (auto it = begin(); it != end();) {
        Page* page = it;
        ++it;
        if (it != end() && isErasedFullPage(page)) {
            releasePage(page, true);
        }
    }
}

bool PageManager::isErasedFullPage(const Page* page)
{
    return page->state() == Page::PageState::FULL && page->getUsedEntryCount() == 0;
}

esp_err_t PageManager::eraseFreeSector(uint32_t ringIndex)
{
    auto err = mPartition->erase_range(freeSectorNumber(ringIndex) * Page::SEC_SIZE, Page::SEC_SIZE);
    if (err == ESP_OK) {
        mFreeSectors[ringIndex].mValue &= ~FREE_SECTOR_NEEDS_ERASE;
    }
    return err;
}

// Released sectors keep the erased items they held until they are reused; a purge erases them
esp_err_t PageManager::eraseReleasedSectors()
{
    for (uint32_t i = 0; i < mFreeCount; ++i) {
        uint32_t index = freeRingIndex(i);
        if (mFreeSectors[index].mValue & FREE_SECTOR_NEEDS_ERASE) {
            auto err = eraseFreeSector(index);
            if (err != ESP_OK) {
                return err;
            }
        }
    }
    return ESP_OK;
}

// Keeps a blank sector among the free ones from ring position first on, so that garbage collection can move items
// without erasing first, and versions that keep a Page object for every sector can still load the partition
esp_err_t PageManager::keepBlankSector(uint32_t first)
{
    if (mFreeCount <= first) {
        return ESP_OK;
    }
    for (uint32_t i = first; i < mFreeCount; ++i) {
        if (!(mFreeSectors[freeRingIndex(i)].mValue & FREE_SECTOR_NEEDS_ERASE)) {
            return ESP_OK;
        }
    }
    return eraseFreeSector(freeRingIndex(first));
}

esp_err_t PageManager::load(Partition *partition, uint32_t baseSector, uint32_t sectorCount, bool allowRepair, bool *pagesReplaced)
{
    if (pagesReplaced != nullptr) {
        *pagesReplaced = false;
    }
    if (partition == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sectorCount == 0 || sectorCount >= FREE_SECTOR_NEEDS_ERASE || baseSector + sectorCount > UINT16_MAX + 1) {
        return ESP_ERR_INVALID_ARG;
    }

    // The ring is allocated before the live image is dropped, so an allocation failure leaves the loaded pages
    // intact
    std::unique_ptr<FreeSector[]> freeSectors(new (nothrow) FreeSector[sectorCount]);
    if (!freeSectors) {
        return ESP_ERR_NO_MEM;
    }
    if (pagesReplaced != nullptr) {
        *pagesReplaced = true;
    }
    // The objects of a previous load are reused before anything is allocated, so a reload of the same partition
    // does not depend on the heap for the pages it already held. Their hash lists are dropped now, so they are not
    // held twice while the sectors are read again.
    while (!mPageList.empty()) {
        Page* page = &mPageList.front();
        mPageList.pop_front();
        page->loadErased(partition, page->getSectorNumber());
        mSparePages.push_back(page);
    }
    mPartition = partition;
    mBaseSector = baseSector;
    mPageCount = sectorCount;
    mFreeSectors.swap(freeSectors);
    mFreeHead = 0;
    mFreeCount = 0;

    for (uint32_t i = 0; i < sectorCount; ++i) {
        Page* page = takePage();
        if (page == nullptr) {
            // A reload holds an object for every page that had data. Released sectors are still written, so free the
            // objects of FULL pages without items found so far instead of growing past that.
            releaseErasedPages();
            page = takePage();
            if (page == nullptr) {
                return ESP_ERR_NO_MEM;
            }
        }
        auto err = page->load(partition, baseSector + i, allowRepair);
        if (err != ESP_OK) {
            mSparePages.push_front(page);
            return err;
        }
        uint32_t seqNumber;
        if (page->getSeqNumber(seqNumber) != ESP_OK) {
            // Blank or corrupt: keep only the sector, and the object for the next one
            pushFreeSector(baseSector + i, page->state() != Page::PageState::UNINITIALIZED);
            mSparePages.push_front(page);
        } else {
            auto pos = std::find_if(std::begin(mPageList), std::end(mPageList), [=](const Page& page) -> bool {
                uint32_t otherSeqNumber;
                return page.getSeqNumber(otherSeqNumber) == ESP_OK && otherSeqNumber > seqNumber;
            });
            if (pos == mPageList.end()) {
                mPageList.push_back(page);
            } else {
                mPageList.insert(pos, page);
            }
        }
    }
    // Blank sectors go ahead of the ones that need an erase (corrupt, or released by a low-memory reload), so
    // they are used first
    FreeSector* ring = mFreeSectors.get();
    for (uint32_t i = 0, blankEnd = 0; i < mFreeCount; ++i) {
        FreeSector sector = ring[i];
        if (!(sector.mValue & FREE_SECTOR_NEEDS_ERASE)) {
            for (uint32_t j = i; j > blankEnd; --j) {
                ring[j] = ring[j - 1];
            }
            ring[blankEnd++] = sector;
        }
    }
    // FULL pages with no items need no Page object. The list is in sequence order, so their sectors go behind the
    // blank ones oldest first, the order in which garbage collection would pick them.
    releaseErasedPages();
    freeExtraSparePages();

    if (mPageList.empty()) {
        mSeqNumber = 0;
        if (!allowRepair) {
            return ESP_OK;
        }
        auto err = activatePage();
        if (err != ESP_OK) {
            return err;
        }
    } else {
        uint32_t lastSeqNo;
        auto err = mPageList.back().getSeqNumber(lastSeqNo);
        if (err != ESP_OK) {
            return err;
        }
        mSeqNumber = lastSeqNo + 1;
    }

    // if power went out after a new item for the given key was written,
    // but before the old one was erased, we end up with a duplicate item
    {
        Page& lastPage = back();
        size_t lastItemIndex = SIZE_MAX;
        Item item;
        size_t itemIndex = 0;
        while (lastPage.findItem(Page::NS_ANY, ItemType::ANY, nullptr, itemIndex, item,
                Page::CHUNK_ANY, VerOffset::VER_ANY, allowRepair) == ESP_OK) {
            itemIndex += item.span;
            lastItemIndex = itemIndex;
        }

        if (lastItemIndex != SIZE_MAX) {
            auto last = PageManager::TPageListIterator(&lastPage);
            TPageListIterator it;

            for (it = begin(); it != last; ++it) {

                if ((it->state() != Page::PageState::FREEING) &&
                        (it->eraseItem(item.nsIndex, item.datatype, item.key,
                                Page::DEFAULT_PURGE_AFTER_ERASE, item.chunkIndex,
                                VerOffset::VER_ANY, allowRepair) == ESP_OK)) {
                    break;
                }
            }
            if ((it == last) && (item.datatype == ItemType::BLOB_IDX)) {
                /* Rare case in which the blob was stored using old format, but power went just after writing
                * blob index during modification. Loop again and delete the old version blob*/
                for (it = begin(); it != last; ++it) {

                    if ((it->state() != Page::PageState::FREEING) &&
                            (it->eraseItem(item.nsIndex, ItemType::BLOB, item.key,
                                    Page::DEFAULT_PURGE_AFTER_ERASE, item.chunkIndex,
                                    VerOffset::VER_ANY, allowRepair) == ESP_OK)) {
                        break;
                    }
                }
            }
        }
    }

    if (!partition->get_readonly()) {
        // Power loss during GC leaves a FREEING page and a partial copy on the new
        // active page. Finish that recovery during init, including when other repairs
        // are deferred. Otherwise stats and iterators observe both copies.
        for (auto it = begin(); it!= end(); ++it) {
            if (it->state() == Page::PageState::FREEING) {
                Page* newPage = &mPageList.back();
                if (newPage->state() == Page::PageState::ACTIVE) {
                    auto err = newPage->erase();
                    if (err != ESP_OK) {
                        return err;
                    }
                    releasePage(newPage, false);
                }
                auto err = activatePage();
                if (err != ESP_OK) {
                    return err;
                }
                newPage = &mPageList.back();

                err = it->copyItems(*newPage);
                if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
                    return err;
                }

                err = it->erase();
                if (err != ESP_OK) {
                    return err;
                }

                releasePage(it, false);
                break;
            }
        }

        releaseErasedPages();

        // A writable partition needs a spare page. Recovering a FREEING page supplies one.
        // A physically read-only partition does not require a spare page.
        if (mFreeCount == 0) {
            return ESP_ERR_NVS_NO_FREE_PAGES;
        }
        // Erasing a released sector is deferred like the other repairs until the storage is opened for writing
        if (allowRepair) {
            auto eraseErr = keepBlankSector(0);
            if (eraseErr != ESP_OK) {
                return eraseErr;
            }
        }
        // So that the first new page after boot does not depend on the heap; not fatal if it fails
        reserveSparePage();
    }

    return ESP_OK;
}

esp_err_t PageManager::requestNewPage()
{
    releaseErasedPages();

    if (mFreeCount == 0) {
        return ESP_ERR_NVS_INVALID_STATE;
    }

    // do we have at least two free pages? in that case no erasing is required
    if (mFreeCount >= 2) {
        // Erase the sector that stays blank before activating, so a failed erase leaves nothing activated
        auto err = keepBlankSector(1);
        if (err != ESP_OK) {
            return err;
        }
        return activatePage();
    }

    // find the page with the highest number of erased items
    TPageListIterator maxUnusedItemsPageIt;
    size_t maxUnusedItems = 0;
    for (auto it = begin(); it != end(); ++it) {

        auto unused =  Page::ENTRY_COUNT - it->getUsedEntryCount();
        if (unused > maxUnusedItems) {
            maxUnusedItemsPageIt = it;
            maxUnusedItems = unused;
        }
    }

    if (maxUnusedItems == 0) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }

    Page* erasedPage = maxUnusedItemsPageIt;

    // Hold the object for the new page before marking the old one FREEING, so running out of memory cannot leave
    // a page half garbage collected
    if (!reserveSparePage()) {
        return ESP_ERR_NO_MEM;
    }

#ifndef NDEBUG
    size_t usedEntries = erasedPage->getUsedEntryCount();
#endif
    esp_err_t err = erasedPage->markFreeing();
    if (err != ESP_OK) {
        return err;
    }

    // Activating a new page first when markFreeing is done. The data recovery from power loss will be
    // driven by the existence of the (transitional) FREEING state of a page.
    err = activatePage();
    if (err != ESP_OK) {
        return err;
    }

    Page* newPage = &mPageList.back();

    err = erasedPage->copyItems(*newPage);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        return err;
    }

    err = erasedPage->erase();
    if (err != ESP_OK) {
        return err;
    }

#ifndef NDEBUG
    NVS_ASSERT_OR_RETURN(usedEntries == newPage->getUsedEntryCount(), ESP_FAIL);
#endif

    releasePage(erasedPage, false);

    return ESP_OK;
}

esp_err_t PageManager::activatePage()
{
    if (mFreeCount == 0) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    if (mFreeSectors[mFreeHead].mValue & FREE_SECTOR_NEEDS_ERASE) {
        auto err = eraseFreeSector(mFreeHead);
        if (err != ESP_OK) {
            return err;
        }
    }
    Page* p = takePage();
    if (p == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    p->loadErased(mPartition, freeSectorNumber(mFreeHead));
    mFreeHead = freeRingIndex(1);
    --mFreeCount;
    mPageList.push_back(p);
    p->setSeqNumber(mSeqNumber);
    ++mSeqNumber;
    return ESP_OK;
}

esp_err_t PageManager::fillStats(nvs_stats_t& nvsStats)
{
    nvsStats.used_entries      = 0;
    nvsStats.free_entries      = 0;
    nvsStats.available_entries = 0;
    nvsStats.total_entries     = 0;
    esp_err_t err = ESP_OK;

    // list of used pages
    for (auto p = mPageList.begin(); p != mPageList.end(); ++p) {
        err = p->calcEntries(nvsStats);
        if (err != ESP_OK) {
            return err;
        }
    }

    // add free pages
    nvsStats.total_entries += mFreeCount * Page::ENTRY_COUNT;
    nvsStats.free_entries  += mFreeCount * Page::ENTRY_COUNT;

    // calculate available entries from free entries by applying reserved page size
    // avoid overflow of size_t declared available_entries in case of free_entries being too low
    nvsStats.available_entries = (nvsStats.free_entries >= Page::ENTRY_COUNT) ? nvsStats.free_entries - Page::ENTRY_COUNT : 0;

    return err;
}

} // namespace nvs
