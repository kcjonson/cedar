#pragma once

// Sweep-line construction of the planar arrangement, with interior regions
// marked per winding rule and left monotone. Ported to modern C++ from libtess2
// (sweep.c / sweep.h) -- the SGI GLU tessellator by Eric Veach, SGI Free Software
// License B 2.0 (http://oss.sgi.com/projects/FreeB/).
//
// Differences from the original: 2D only (no 3D normal/projection; s,t are the
// position); only the ODD and NONZERO winding rules; no user-data coordinate
// interpolation at intersections; std-backed priority queue and region pool; the
// setjmp/longjmp out-of-memory escape is gone (mesh ops always succeed here).
// Coordinates are doubles, as GLU's are and libtess2's aren't.
//
// The sweep keeps its active edges in order by asking which side of an edge a
// vertex is on, and reads that order back as topology. Every answer has to fit one
// set of straight edges: if rounding lets two of them contradict each other, the
// edges meeting at a vertex stop being neighbours, and regions get closed against
// the wrong edges. So edgeSign is exact, and a crossing is placed on its edges.

#include "cedar/vector/tess/Dict.h"
#include "cedar/vector/tess/Mesh.h"
#include "cedar/vector/tess/PriorityQueue.h"

#include <deque>
#include <memory>

namespace cedar::tess {

	enum class WindingRule {
		Odd,	 // SVG even-odd
		NonZero, // SVG nonzero (default)
	};

	// The region between a pair of adjacent edges crossing the sweep line.
	struct ActiveRegion {
		HalfEdge* eUp{nullptr};		   // upper edge, directed right to left
		DictNode* nodeUp{nullptr};	   // dictionary node for eUp
		int		  windingNumber{0};	   // winding number of this region
		bool	  inside{false};	   // is this region inside the polygon?
		bool	  sentinel{false};	   // a fake edge at t = +/- infinity
		bool	  dirty{false};		   // an edge changed; intersection not yet checked
		bool	  fixUpperEdge{false}; // a temporary edge from connectRightVertex
	};

	class Sweep {
	  public:
		Sweep(Mesh& tessMesh, WindingRule rule, const double boundsMin[2], const double boundsMax[2]);

		Sweep(const Sweep&) = delete;
		Sweep& operator=(const Sweep&) = delete;

		// Build the arrangement and mark interior monotone regions. The event vertex
		// is read by the dictionary comparator during this call.
		void computeInterior();

	  private:
		static bool edgeLeqThunk(void* frame, ActiveRegion* reg1, ActiveRegion* reg2);
		bool		edgeLeq(ActiveRegion* reg1, ActiveRegion* reg2) const;

		ActiveRegion* regionBelow(ActiveRegion* r) const { return dictKey(dictPred(r->nodeUp)); }
		ActiveRegion* regionAbove(ActiveRegion* r) const { return dictKey(dictSucc(r->nodeUp)); }

		ActiveRegion* allocRegion();
		void		  deleteRegion(ActiveRegion* reg);
		void		  replaceUpperEdge(ActiveRegion* reg, HalfEdge* newEdge);
		ActiveRegion* topLeftRegion(ActiveRegion* reg);
		ActiveRegion* topRightRegion(ActiveRegion* reg);
		ActiveRegion* addRegionBelow(ActiveRegion* regAbove, HalfEdge* eNewUp);
		bool		  isWindingInside(int n) const;
		void		  computeWinding(ActiveRegion* reg);
		void		  finishRegion(ActiveRegion* reg);
		HalfEdge*	  finishLeftRegions(ActiveRegion* regFirst, ActiveRegion* regLast);
		void		  addRightEdges(ActiveRegion* regUp, HalfEdge* eFirst, HalfEdge* eLast, HalfEdge* eTopLeft, bool cleanUp);
		void		  spliceMergeVertices(HalfEdge* e1, HalfEdge* e2);
		bool		  checkForRightSplice(ActiveRegion* regUp);
		bool		  checkForLeftSplice(ActiveRegion* regUp);
		bool		  checkForIntersect(ActiveRegion* regUp);
		void		  walkDirtyRegions(ActiveRegion* regUp);
		void		  connectRightVertex(ActiveRegion* regUp, HalfEdge* eBottomLeft);
		void		  connectLeftDegenerate(ActiveRegion* regUp, Vertex* vEvent);
		void		  connectLeftVertex(Vertex* vEvent);
		void		  sweepEvent(Vertex* vEvent);
		void		  addSentinel(double smin, double smax, double t);
		void		  initEdgeDict();
		void		  doneEdgeDict();
		void		  removeDegenerateEdges();
		void		  initPriorityQ();
		void		  removeDegenerateFaces();

		Mesh&					 mesh;
		WindingRule				 windingRule;
		Vertex*					 event{nullptr};
		std::unique_ptr<Dict>	 dict;
		PriorityQueue			 pq;
		std::deque<ActiveRegion> regionPool;
		double					 bmin[2]{0.0, 0.0};
		double					 bmax[2]{0.0, 0.0};
	};

} // namespace cedar::tess
